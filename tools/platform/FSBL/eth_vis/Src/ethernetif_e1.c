/* Board/PHY/RX callback pattern adapted from ST's pinned raw UDP example.
 * Copyright (c) 2024 STMicroelectronics. License: licenses/ST_CLASSIC_LICENSE.md.
 * E1 uses a persistent TX bounce buffer and an intentionally blocking completion wait.
 */
#include "eth_e1.h"
#include "eth_e1_config.h"
#include "eth_e1_identity.h"
#include "ethernetif_e1.h"
#include "lan8742.h"
#include "lwip/etharp.h"
#include "lwip/pbuf.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    struct pbuf_custom custom;
    bool in_use;
    _Alignas(32) uint8_t payload[ETH_E1_PACKET_BYTES];
} rx_slot_t;

ETH_HandleTypeDef g_e1_eth;
static ETH_DMADescTypeDef rx_desc[ETH_DMA_CH_CNT][ETH_RX_DESC_CNT]
    __attribute__((section(".eth_desc.rx"), aligned(32)));
static ETH_DMADescTypeDef tx_desc[ETH_DMA_CH_CNT][ETH_TX_DESC_CNT]
    __attribute__((section(".eth_desc.tx"), aligned(32)));
static rx_slot_t rx_slots[ETH_E1_RX_SLOTS] __attribute__((section(".eth_data.rx"), aligned(32)));
static uint8_t tx_payload[ETH_E1_PACKET_BYTES] __attribute__((section(".eth_data.tx"), aligned(32)));
static uint8_t mac_address[6];
static bool failed, tx_busy, tx_quarantined;
static uint32_t tx_packets, rx_packets, rx_no_slot;
static volatile uint32_t rx_irqs, tx_irqs, error_irqs;

_Static_assert(ETH_E1_RX_SLOTS > ETH_DMA_CH_CNT * ETH_RX_DESC_CNT, "Insufficient RX slots");
_Static_assert(sizeof(rx_slot_t) % 32U == 0U, "RX slots must occupy whole cache lines");

static void rx_free(struct pbuf *p) {
    rx_slot_t *slot = (rx_slot_t *)((uint8_t *)p - offsetof(rx_slot_t, custom));
    slot->in_use = false;
}

void HAL_ETH_RxAllocateCallback(uint8_t **buffer) {
    for (unsigned i = 0; i < ETH_E1_RX_SLOTS; ++i) {
        rx_slot_t *slot = &rx_slots[i];
        if (!slot->in_use) {
            slot->in_use = true;
            slot->custom.custom_free_function = rx_free;
            if (pbuf_alloced_custom(PBUF_RAW, 0, PBUF_REF, &slot->custom,
                                   slot->payload, sizeof slot->payload) != NULL) {
                *buffer = slot->payload;
                return;
            }
            slot->in_use = false;
            break;
        }
    }
    ++rx_no_slot;
    *buffer = NULL;
}

void HAL_ETH_RxLinkCallback(void **start, void **end, uint8_t *buffer, uint16_t length) {
    rx_slot_t *slot = (rx_slot_t *)(buffer - offsetof(rx_slot_t, payload));
    struct pbuf *p = &slot->custom.pbuf;
    p->next = NULL;
    p->len = length;
    p->tot_len = 0;
    if (*start == NULL) {
        *start = p;
    } else {
        ((struct pbuf *)*end)->next = p;
    }
    *end = p;
    for (p = *start; p != NULL; p = p->next) {
        p->tot_len += length;
    }
}

void HAL_ETH_TxFreeCallback(uint32_t *buffer) {
    if ((void *)buffer == (void *)tx_payload && !tx_quarantined) {
        tx_busy = false;
    }
}

/* HAL IRQ dispatch only records these counters. No stack or printf calls in callbacks. */
void HAL_ETH_RxCpltCallback(ETH_HandleTypeDef *heth) { (void)heth; ++rx_irqs; }
void HAL_ETH_TxCpltCallback(ETH_HandleTypeDef *heth) { (void)heth; ++tx_irqs; }
void HAL_ETH_ErrorCallback(ETH_HandleTypeDef *heth) { (void)heth; ++error_irqs; }

static err_t e1_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (ethernetif_e1_failed() || tx_busy || tx_quarantined) {
        return ERR_IF;
    }
    if (p->tot_len == 0U || p->tot_len > sizeof tx_payload ||
        pbuf_copy_partial(p, tx_payload, p->tot_len, 0) != p->tot_len) {
        return ERR_BUF;
    }
    ETH_BufferTypeDef buffer = { .buffer = tx_payload, .len = p->tot_len, .next = NULL };
    ETH_TxPacketConfigTypeDef config = { .Attributes = ETH_TX_PACKETS_FEATURES_CRCPAD,
        .CRCPadCtrl = ETH_CRC_PAD_INSERT, .Length = p->tot_len, .TxBuffer = &buffer,
        .pData = tx_payload, .TxDMACh = ETH_DMA_CH0_IDX };
    ETH_DMADescTypeDef *desc = &tx_desc[0][g_e1_eth.TxDescList[0].CurTxDesc];
    tx_busy = true;
    /* Complete CPU payload stores before the HAL gives its Device descriptor to DMA. */
    __DSB();
    HAL_StatusTypeDef status = HAL_ETH_Transmit_IT(&g_e1_eth, &config);
    if (status == HAL_OK) {
        uint32_t start = HAL_GetTick();
        /* E1 ONLY: ToF is inactive. This must not be reused for continuous streaming. */
        while ((desc->DESC3 & ETH_DMATXNDESCWBF_OWN) != 0U &&
               (uint32_t)(HAL_GetTick() - start) < ETH_E1_TX_TIMEOUT_MS &&
               (g_e1_eth.DMAErrorCode & ETH_DMACxSR_FBE) == 0U) {
        }
        if ((desc->DESC3 & (ETH_DMATXNDESCWBF_OWN | ETH_DMATXNDESCWBF_ES)) == 0U &&
            !ethernetif_e1_failed()) {
            status = HAL_ETH_ReleaseTxPacket(&g_e1_eth);
            if (status == HAL_OK && !tx_busy) {
                ++tx_packets;
                return ERR_OK;
            }
        }
    }
    /* Even a failed submission can retain DMA references. Keep this buffer unchanged until reset. */
    tx_quarantined = true;
    failed = true;
    printf("[E1 TX ERROR] status=%d desc=0x%08lX hal=0x%08lX dma=0x%08lX quarantined=1\n",
           (int)status, (unsigned long)desc->DESC3, (unsigned long)g_e1_eth.ErrorCode,
           (unsigned long)g_e1_eth.DMAErrorCode);
    return ERR_IF;
}

void ethernetif_e1_poll(struct netif *netif) {
    if (failed || !netif_is_link_up(netif)) {
        return;
    }
    for (unsigned budget = 0; budget < 4; ++budget) {
        struct pbuf *p = NULL;
        if (HAL_ETH_ReadData(&g_e1_eth, (void **)&p) != HAL_OK || p == NULL) {
            break;
        }
        __DMB(); /* Observe completed DMA payload after descriptor ownership is returned. */
        ++rx_packets;
        /* Detect a peer announcing our static IP; never continue on an observed conflict. */
        uint8_t arp[42];
        if (pbuf_copy_partial(p, arp, sizeof arp, 0) == sizeof arp && arp[12] == 8 &&
            arp[13] == 6 && arp[16] == 8 && arp[17] == 0 && arp[18] == 6 && arp[19] == 4 &&
            memcmp(&arp[28], netif_ip4_addr(netif), 4) == 0 &&
            memcmp(&arp[22], mac_address, 6) != 0) {
            printf("[E1 IP ERROR] duplicate board IPv4 address observed; stopping network\n");
            failed = true;
            pbuf_free(p);
            return;
        }
        if (netif->input(p, netif) != ERR_OK) {
            pbuf_free(p);
        }
    }
    if ((g_e1_eth.DMAErrorCode & ETH_DMACxSR_FBE) != 0U) {
        failed = true;
    }
}

bool ethernetif_e1_failed(void) {
    return failed || (g_e1_eth.DMAErrorCode & ETH_DMACxSR_FBE) != 0U;
}

void ethernetif_e1_diagnostics(void) {
    printf("[E1 DMA] tx=%lu rx=%lu irq_rx=%lu irq_tx=%lu irq_err=%lu rx_pool_empty=%lu "
           "hal=0x%08lX dma=0x%08lX mac=0x%08lX\n",
           (unsigned long)tx_packets, (unsigned long)rx_packets, (unsigned long)rx_irqs,
           (unsigned long)tx_irqs, (unsigned long)error_irqs, (unsigned long)rx_no_slot,
           (unsigned long)HAL_ETH_GetError(&g_e1_eth), (unsigned long)HAL_ETH_GetDMAError(&g_e1_eth),
           (unsigned long)HAL_ETH_GetMACError(&g_e1_eth));
    if (g_e1_eth.Instance == ETH1) {
        printf("[E1 DMA] state=%lu ch0=0x%08lX ch1=0x%08lX MDIO=0x%08lX\n",
               (unsigned long)g_e1_eth.gState, (unsigned long)ETH1->DMA_CH[0].DMACSR,
               (unsigned long)ETH1->DMA_CH[1].DMACSR, (unsigned long)ETH1->MACMDIOAR);
    }
}

static lan8742_Object_t phy;
static int32_t previous_link = INT32_MIN;

static int32_t phy_io_init(void) {
    HAL_ETH_SetMDIOClockRange(&g_e1_eth);
    return 0;
}
static int32_t phy_io_deinit(void) { return 0; }
static int32_t phy_read(uint32_t address, uint32_t reg, uint32_t *value) {
    return HAL_ETH_ReadPHYRegister(&g_e1_eth, address, reg, value) == HAL_OK ? 0 : -1;
}
static int32_t phy_write(uint32_t address, uint32_t reg, uint32_t value) {
    return HAL_ETH_WritePHYRegister(&g_e1_eth, address, reg, value) == HAL_OK ? 0 : -1;
}
static int32_t phy_tick(void) { return (int32_t)HAL_GetTick(); }
u32_t sys_now(void) { return HAL_GetTick(); }

err_t ethernetif_e1_init(struct netif *netif) {
    const uint32_t uid[3] = { HAL_GetUIDw0(), HAL_GetUIDw1(), HAL_GetUIDw2() };
    if (!eth_e1_make_mac(uid, mac_address)) {
        printf("[E1 MAC ERROR] invalid UID; no fallback/shared MAC used\n");
        return ERR_IF;
    }
    printf("[E1 MAC] %02X:%02X:%02X:%02X:%02X:%02X locally-administered UID-derived; no OTP writes\n",
           mac_address[0], mac_address[1], mac_address[2], mac_address[3], mac_address[4], mac_address[5]);
    RCC_PeriphCLKInitTypeDef clocks = {
        .PeriphClockSelection = RCC_PERIPHCLK_ETH1 | RCC_PERIPHCLK_ETH1PHY,
        .Eth1ClockSelection = RCC_ETH1CLKSOURCE_HCLK, .Eth1PhyInterfaceSelection = RCC_ETH1PHYIF_RMII
    };
    if (HAL_RCCEx_PeriphCLKConfig(&clocks) != HAL_OK) {
        printf("[E1 CLOCK ERROR] ETH-only clock selection failed\n");
        return ERR_IF;
    }
    g_e1_eth.Instance = ETH1;
    g_e1_eth.Init.MACAddr = mac_address;
    g_e1_eth.Init.MediaInterface = HAL_ETH_RMII_MODE;
    g_e1_eth.Init.RxBuffLen = ETH_E1_PACKET_BYTES;
    for (unsigned ch = 0; ch < ETH_DMA_CH_CNT; ++ch) {
        g_e1_eth.Init.TxDesc[ch] = tx_desc[ch];
        g_e1_eth.Init.RxDesc[ch] = rx_desc[ch];
    }
    HAL_StatusTypeDef status = HAL_ETH_Init(&g_e1_eth);
    printf("[E1 MAC] HAL_ETH_Init rc=%d error=0x%08lX HCLK=%lu CCIPR2=0x%08lX GPIO_security_ok=%u\n",
           (int)status, (unsigned long)g_e1_eth.ErrorCode, (unsigned long)HAL_RCC_GetHCLKFreq(),
           (unsigned long)RCC->CCIPR2, (unsigned)eth_e1_pins_ok());
    if (status != HAL_OK || !eth_e1_pins_ok()) {
        return ERR_IF;
    }
    netif->name[0] = 'e';
    netif->name[1] = '1';
    netif->hostname = "vl53l9-e1";
    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, mac_address, 6);
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    netif->output = etharp_output;
    netif->linkoutput = e1_linkoutput;
    lan8742_IOCtx_t io = { .Init = phy_io_init, .DeInit = phy_io_deinit,
                          .ReadReg = phy_read, .WriteReg = phy_write, .GetTick = phy_tick };
    int32_t result = LAN8742_RegisterBusIO(&phy, &io);
    if (result == LAN8742_STATUS_OK) {
        result = LAN8742_Init(&phy);
    }
    if (result != LAN8742_STATUS_OK) {
        printf("[E1 PHY ERROR] driver init rc=%ld (check MDIO/REF_CLK/power)\n", (long)result);
        return ERR_IF;
    }
    uint32_t id1 = 0, id2 = 0;
    if (phy_read(phy.DevAddr, LAN8742_PHYI1R, &id1) != 0 ||
        phy_read(phy.DevAddr, LAN8742_PHYI2R, &id2) != 0) {
        printf("[E1 PHY ERROR] identifier read failed\n");
        return ERR_IF;
    }
    uint32_t id = (id1 << 16) | (id2 & 0xffffU);
    printf("[E1 PHY] address=%lu id=0x%08lX\n", (unsigned long)phy.DevAddr, (unsigned long)id);
    /* Microchip DS00001989A PHY identifier/model; the low nibble is silicon revision. */
    if ((id & 0xfffffff0U) != 0x0007c130U) {
        printf("[E1 PHY ERROR] unexpected PHY model; expected LAN8742 0x0007C13x\n");
        return ERR_IF;
    }
    result = LAN8742_StartAutoNego(&phy);
    if (result != LAN8742_STATUS_OK) {
        printf("[E1 PHY ERROR] auto-negotiation setup rc=%ld\n", (long)result);
        return ERR_IF;
    }
    return ERR_OK;
}

bool ethernetif_e1_link_poll(struct netif *netif) {
    if (ethernetif_e1_failed()) {
        return false;
    }
    int32_t state = LAN8742_GetLinkState(&phy);
    if (state < 0) {
        printf("[E1 PHY ERROR] link read rc=%ld\n", (long)state);
        failed = true;
        return false;
    }
    uint32_t speed = 0, duplex = 0;
    switch (state) {
    case LAN8742_STATUS_100MBITS_FULLDUPLEX: speed = ETH_SPEED_100M; duplex = ETH_FULLDUPLEX_MODE; break;
    case LAN8742_STATUS_100MBITS_HALFDUPLEX: speed = ETH_SPEED_100M; duplex = ETH_HALFDUPLEX_MODE; break;
    case LAN8742_STATUS_10MBITS_FULLDUPLEX: speed = ETH_SPEED_10M; duplex = ETH_FULLDUPLEX_MODE; break;
    case LAN8742_STATUS_10MBITS_HALFDUPLEX: speed = ETH_SPEED_10M; duplex = ETH_HALFDUPLEX_MODE; break;
    default:
        if (netif_is_link_up(netif)) {
            netif_set_down(netif);
            netif_set_link_down(netif);
            /* No speculative DMA stop/rebuild/reuse during this isolated bring-up. */
            printf("[E1 LINK] lost established link; retain DMA storage and reset manually\n");
            failed = true;
            return false;
        }
        if (state != previous_link) {
            printf("[E1 LINK] %s state=%ld\n", state == LAN8742_STATUS_LINK_DOWN ? "down" : "negotiating", (long)state);
        }
        previous_link = state;
        return !failed;
    }
    if (state != previous_link || !netif_is_link_up(netif)) {
        if (netif_is_link_up(netif)) {
            printf("[E1 LINK] negotiated mode changed; retain DMA storage and reset manually\n");
            failed = true;
            return false;
        }
        ETH_MACConfigTypeDef config = {0};
        if (HAL_ETH_GetMACConfig(&g_e1_eth, &config) != HAL_OK) {
            failed = true;
            return false;
        }
        config.Speed = speed;
        config.DuplexMode = duplex;
        if (HAL_ETH_SetMACConfig(&g_e1_eth, &config) != HAL_OK || HAL_ETH_Start_IT(&g_e1_eth) != HAL_OK) {
            printf("[E1 MAC ERROR] start/config failed error=0x%08lX\n", (unsigned long)g_e1_eth.ErrorCode);
            failed = true;
            return false;
        }
        printf("[E1 LINK] up speed=%uMbps duplex=%s\n", speed == ETH_SPEED_100M ? 100U : 10U,
               duplex == ETH_FULLDUPLEX_MODE ? "full" : "half");
        netif_set_link_up(netif);
        netif_set_up(netif);
    }
    previous_link = state;
    return !ethernetif_e1_failed();
}
