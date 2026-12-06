/* Board/PHY/RX callback pattern adapted from ST's pinned raw UDP example.
 * Copyright (c) 2024 STMicroelectronics. License: licenses/ST_CLASSIC_LICENSE.md.
 * E2 uses the same persistent TX bounce buffer, with foreground completion polling.
 */
#include "eth_e1.h"
#include "eth_e1_config.h"
#include "eth_e1_identity.h"
#include "ethernetif_e1.h"
#include "eth_rx_diag.h"
#include "eth_e2_console.h"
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
static ETH_DMADescTypeDef *tx_active_desc;
static uint32_t tx_started_ms, tx_backpressure;
static uint32_t tx_packets, rx_packets, rx_no_slot;
static volatile uint32_t rx_irqs, tx_irqs, error_irqs;
static volatile uint32_t error_latched, diag_phase, last_poll_ms, irq_sequence;
static volatile uint32_t poll_calls, rx_start_call_ms;
static uint32_t first_poll_ms, max_poll_gap_ms;
typedef struct {
    uint32_t tick_ms, sequence, phase, last_poll_ms, poll_gap_ms;
    uint32_t poll_calls, rx_start_call_ms;
    uint32_t after_hal;
    uint32_t state, hal_before, dma_before, mac_isr, rx_op_ch, tx_active;
    uint32_t slots_in_use, slot_mask;
    uint32_t csr[ETH_DMA_CH_CNT], ier[ETH_DMA_CH_CNT], current[ETH_DMA_CH_CNT], tail[ETH_DMA_CH_CNT];
    uint32_t rx_index[ETH_DMA_CH_CNT], build_index[ETH_DMA_CH_CNT], build_count[ETH_DMA_CH_CNT];
    uint32_t own_mask[ETH_DMA_CH_CNT], desc3[ETH_DMA_CH_CNT][ETH_RX_DESC_CNT];
    uint32_t backup[ETH_DMA_CH_CNT][ETH_RX_DESC_CNT];
    volatile uint32_t valid;
} first_abnormal_t;
static first_abnormal_t first_abnormal;
static struct { uint32_t hal, dma, mac, state; } first_callback;
static bool first_printed;
static void capture_irq_snapshot(bool after_hal);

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
void HAL_ETH_ErrorCallback(ETH_HandleTypeDef *heth) {
    ++error_irqs;
    if (error_latched==0U) {
        /* An error may assert between the pre-hook and HAL's own status read.
         * Preserve the FIRST callback even then, and label its post-HAL snapshot. */
        if (first_abnormal.valid==0U) capture_irq_snapshot(true);
        /* MACErrorCode is cleared by HAL immediately after this callback. */
        first_callback.hal=heth->ErrorCode; first_callback.dma=heth->DMAErrorCode;
        first_callback.mac=heth->MACErrorCode; first_callback.state=heth->gState;
        __DMB();
    }
    /* E2 diagnostic containment: ANY abnormal callback stops new work, including RBU.
     * Never infer completed abort/recovery from a software flag or erase HAL history. */
    error_latched=1U;
}

static void capture_irq_snapshot(bool after_hal) {
    if (first_abnormal.valid!=0U || g_e1_eth.Instance!=ETH1) return;
    uint32_t csr[ETH_DMA_CH_CNT],ier[ETH_DMA_CH_CNT];
    bool abnormal=false;
    for (unsigned ch=0;ch<ETH_DMA_CH_CNT;++ch) {
        csr[ch]=ETH1->DMA_CH[ch].DMACSR; ier[ch]=ETH1->DMA_CH[ch].DMACIER;
        abnormal|=((csr[ch]&ETH_DMACxSR_AIS)!=0U && (ier[ch]&ETH_DMACxIER_AIE)!=0U);
    }
    uint32_t mac=ETH1->MACISR;
    abnormal|=(mac&(ETH_MACIER_RXSTSIE|ETH_MACIER_TXSTSIE))!=0U;
    if (!abnormal && !after_hal) return;
    first_abnormal.after_hal=after_hal;
    first_abnormal.tick_ms=HAL_GetTick(); first_abnormal.sequence=irq_sequence;
    first_abnormal.phase=diag_phase; first_abnormal.last_poll_ms=last_poll_ms;
    first_abnormal.poll_calls=poll_calls; first_abnormal.rx_start_call_ms=rx_start_call_ms;
    first_abnormal.poll_gap_ms=first_abnormal.tick_ms-(poll_calls ? last_poll_ms : rx_start_call_ms);
    first_abnormal.state=g_e1_eth.gState; first_abnormal.hal_before=g_e1_eth.ErrorCode;
    first_abnormal.dma_before=g_e1_eth.DMAErrorCode; first_abnormal.mac_isr=mac;
    first_abnormal.rx_op_ch=g_e1_eth.RxOpCH; first_abnormal.tx_active=tx_busy;
    for (unsigned i=0;i<ETH_E1_RX_SLOTS;++i) {
        if (rx_slots[i].in_use) {++first_abnormal.slots_in_use;first_abnormal.slot_mask|=1U<<i;}
    }
    for (unsigned ch=0;ch<ETH_DMA_CH_CNT;++ch) {
        first_abnormal.csr[ch]=csr[ch]; first_abnormal.ier[ch]=ier[ch];
        first_abnormal.current[ch]=ETH1->DMA_CH[ch].DMACCARXDR;
        first_abnormal.tail[ch]=ETH1->DMA_CH[ch].DMACRXDTPR;
        first_abnormal.rx_index[ch]=g_e1_eth.RxDescList[ch].RxDescIdx;
        first_abnormal.build_index[ch]=g_e1_eth.RxDescList[ch].RxBuildDescIdx;
        first_abnormal.build_count[ch]=g_e1_eth.RxDescList[ch].RxBuildDescCnt;
        for (unsigned i=0;i<ETH_RX_DESC_CNT;++i) {
            uint32_t desc=rx_desc[ch][i].DESC3;
            first_abnormal.desc3[ch][i]=desc;
            first_abnormal.backup[ch][i]=rx_desc[ch][i].BackupAddr0;
            if ((desc&ETH_DMARXNDESCWBF_OWN)!=0U) first_abnormal.own_mask[ch]|=1U<<i;
        }
    }
    /* DMA may progress during these observations. No read-clear MAC status or drop
     * counter is touched; HAL sees its original flags and performs the normal ACK. */
    __DMB(); first_abnormal.valid=1U;
}

void ethernetif_e2_irq_capture(void) {
    ++irq_sequence;
    capture_irq_snapshot(false);
}

void ethernetif_e2_dump_first_abnormal(void) {
    if (first_abnormal.valid==0U || first_printed) return;
    uint32_t primask=__get_PRIMASK(); __disable_irq();
    first_abnormal_t record=first_abnormal;
    uint32_t cb_hal=first_callback.hal,cb_dma=first_callback.dma;
    uint32_t cb_mac=first_callback.mac,cb_state=first_callback.state;
    __set_PRIMASK(primask); first_printed=true;
    printf("[E2 ETH FIRST] irq=%lu t_ms=%lu phase=%lu poll_gap_ms=%lu tx_busy=%lu rx_op_ch=%lu slots=%lu/%u mask=%03lX\n",
           (unsigned long)record.sequence,(unsigned long)record.tick_ms,(unsigned long)record.phase,
           (unsigned long)record.poll_gap_ms,(unsigned long)record.tx_active,(unsigned long)record.rx_op_ch,
           (unsigned long)record.slots_in_use,ETH_E1_RX_SLOTS,(unsigned long)record.slot_mask);
    printf("[E2 ETH FIRST] poll_calls=%lu last_poll_ms=%lu start_call_ms=%lu\n",
           (unsigned long)record.poll_calls,(unsigned long)record.last_poll_ms,(unsigned long)record.rx_start_call_ms);
    printf("[E2 ETH FIRST] after_hal=%lu state=%lX hal_at_capture=%08lX dma_at_capture=%08lX MACISR=%08lX callback_state=%lX hal=%08lX dma=%08lX mac=%08lX stop_latched=%lu\n",
           (unsigned long)record.after_hal,
           (unsigned long)record.state,(unsigned long)record.hal_before,(unsigned long)record.dma_before,
           (unsigned long)record.mac_isr,(unsigned long)cb_state,(unsigned long)cb_hal,(unsigned long)cb_dma,
           (unsigned long)cb_mac,(unsigned long)error_latched);
    for (unsigned ch=0;ch<ETH_DMA_CH_CNT;++ch) {
        printf("[E2 ETH FIRST] ch=%u CSR=%08lX IER=%08lX own=%lX rx_idx=%lu build_idx=%lu pending=%lu current=%08lX tail=%08lX\n",
               ch,(unsigned long)record.csr[ch],(unsigned long)record.ier[ch],(unsigned long)record.own_mask[ch],
               (unsigned long)record.rx_index[ch],(unsigned long)record.build_index[ch],
               (unsigned long)record.build_count[ch],(unsigned long)record.current[ch],(unsigned long)record.tail[ch]);
        for (unsigned i=0;i<ETH_RX_DESC_CNT;++i) {
            printf("[E2 ETH FIRST] ch=%u desc=%u DESC3=%08lX buffer=%08lX\n",ch,i,
                   (unsigned long)record.desc3[ch][i],(unsigned long)record.backup[ch][i]);
        }
    }
}

static err_t e1_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (ethernetif_e1_failed() || tx_quarantined) {
        return ERR_IF;
    }
    /* RX input/timers may send ARP/ICMP. Never wait or recursively poll lwIP. */
    if (tx_busy) { ++tx_backpressure; return ERR_MEM; }
    if (p->tot_len == 0U || p->tot_len > sizeof tx_payload ||
        pbuf_copy_partial(p, tx_payload, p->tot_len, 0) != p->tot_len) {
        return ERR_BUF;
    }
    ETH_BufferTypeDef buffer = { .buffer = tx_payload, .len = p->tot_len, .next = NULL };
    ETH_TxPacketConfigTypeDef config = { .Attributes = ETH_TX_PACKETS_FEATURES_CRCPAD,
        .CRCPadCtrl = ETH_CRC_PAD_INSERT, .Length = p->tot_len, .TxBuffer = &buffer,
        .pData = tx_payload, .TxDMACh = ETH_DMA_CH0_IDX };
    tx_active_desc = &tx_desc[0][g_e1_eth.TxDescList[0].CurTxDesc];
    tx_busy = true;
    uint32_t saved_phase=diag_phase;
    diag_phase=ETH_RX_DIAG_TX_SUBMIT;
    tx_started_ms=HAL_GetTick();
    /* Complete CPU payload stores before the HAL gives its Device descriptor to DMA. */
    __DSB();
    HAL_StatusTypeDef status = HAL_ETH_Transmit_IT(&g_e1_eth, &config);
    if (status == HAL_OK && !ethernetif_e1_failed()) {
        diag_phase=saved_phase;
        return ERR_OK; /* Accepted; persistent bounce buffer is still DMA-owned. */
    }
    /* Even a failed submission can retain DMA references. Keep this buffer unchanged until reset. */
    tx_quarantined = true;
    failed = true;
    diag_phase=saved_phase;
    printf("[E1 TX ERROR] status=%d desc=0x%08lX hal=0x%08lX dma=0x%08lX quarantined=1\n",
           (int)status, (unsigned long)tx_active_desc->DESC3, (unsigned long)g_e1_eth.ErrorCode,
           (unsigned long)g_e1_eth.DMAErrorCode);
    return ERR_IF;
}

bool ethernetif_e2_tx_idle(void) {
    return !tx_busy && !tx_quarantined && !ethernetif_e1_failed();
}

void ethernetif_e2_tx_poll(void) {
    if (!tx_busy || tx_quarantined) return;
    uint32_t saved_phase=diag_phase; diag_phase=ETH_RX_DIAG_TX_WAIT;
    uint32_t desc=tx_active_desc->DESC3;
    if (ethernetif_e1_failed()) goto quarantine;
    if ((desc&ETH_DMATXNDESCWBF_OWN)!=0U) {
        if ((uint32_t)(HAL_GetTick()-tx_started_ms)<ETH_E1_TX_TIMEOUT_MS) {
            diag_phase=saved_phase; return;
        }
        goto quarantine;
    }
    __DMB();
    if ((desc&ETH_DMATXNDESCWBF_ES)!=0U ||
        HAL_ETH_ReleaseTxPacket(&g_e1_eth)!=HAL_OK || tx_busy || ethernetif_e1_failed()) goto quarantine;
    ++tx_packets; diag_phase=saved_phase; return;
quarantine:
    tx_quarantined=true; failed=true; diag_phase=saved_phase;
    printf("[E2 TX ERROR] desc=0x%08lX hal=0x%08lX dma=0x%08lX quarantined=1\n",
           (unsigned long)desc,(unsigned long)g_e1_eth.ErrorCode,(unsigned long)g_e1_eth.DMAErrorCode);
}

void ethernetif_e1_poll(struct netif *netif) {
    if (ethernetif_e1_failed() || !netif_is_link_up(netif)) {
        return;
    }
    uint32_t saved_phase=diag_phase;
    uint32_t now=HAL_GetTick();
    if (poll_calls==0U) first_poll_ms=now;
    else if ((uint32_t)(now-last_poll_ms)>max_poll_gap_ms) max_poll_gap_ms=now-last_poll_ms;
    last_poll_ms=now;
    ++poll_calls;
    for (unsigned ch=0;ch<ETH_DMA_RX_CH_CNT && !ethernetif_e1_failed();++ch) {
      /* HAL_ReadData reads only RxOpCH. RxCH is a transient ISR callback mask. */
      g_e1_eth.RxOpCH=ch;
      for (unsigned budget = 0; budget < ETH_RX_DESC_CNT && !ethernetif_e1_failed(); ++budget) {
        diag_phase=ETH_RX_DIAG_POLL;
        struct pbuf *p = NULL;
        if (HAL_ETH_ReadData(&g_e1_eth, (void **)&p) != HAL_OK || p == NULL) {
            break;
        }
        if (ethernetif_e1_failed()) {
            /* An abnormal IRQ can preempt HAL replenishment. Retain this packet's
             * slot until reset; do not dispatch or recycle it after containment. */
            diag_phase=saved_phase;
            return;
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
            g_e1_eth.RxOpCH=0; diag_phase=saved_phase;
            return;
        }
        diag_phase=ETH_RX_DIAG_INPUT;
        if (netif->input(p, netif) != ERR_OK) {
            pbuf_free(p);
        }
      }
    }
    g_e1_eth.RxOpCH=0; diag_phase=saved_phase;
    if ((g_e1_eth.DMAErrorCode & ETH_DMACxSR_FBE) != 0U) {
        failed = true;
    }
}

bool ethernetif_e1_failed(void) {
    return failed || error_latched!=0U || g_e1_eth.gState==HAL_ETH_STATE_ERROR ||
           (g_e1_eth.DMAErrorCode & ETH_DMACxSR_FBE) != 0U;
}

void ethernetif_e1_diagnostics(void) {
    ethernetif_e2_dump_first_abnormal();
    printf("[E1 DMA] tx=%lu rx=%lu irq_rx=%lu irq_tx=%lu irq_err=%lu rx_pool_empty=%lu "
           "hal=0x%08lX dma=0x%08lX mac=0x%08lX\n",
           (unsigned long)tx_packets, (unsigned long)rx_packets, (unsigned long)rx_irqs,
           (unsigned long)tx_irqs, (unsigned long)error_irqs, (unsigned long)rx_no_slot,
           (unsigned long)HAL_ETH_GetError(&g_e1_eth), (unsigned long)HAL_ETH_GetDMAError(&g_e1_eth),
           (unsigned long)HAL_ETH_GetMACError(&g_e1_eth));
    printf("[E2 SERVICE] poll_calls=%lu first_poll_delay_ms=%lu max_poll_gap_ms=%lu tx_backpressure=%lu\n",
           (unsigned long)poll_calls,(unsigned long)(poll_calls ? first_poll_ms-rx_start_call_ms : 0U),
           (unsigned long)max_poll_gap_ms,(unsigned long)tx_backpressure);
    if (g_e1_eth.Instance == ETH1) {
        printf("[E1 DMA] state=%lu ch0=0x%08lX ch1=0x%08lX MDIO=0x%08lX\n",
               (unsigned long)g_e1_eth.gState, (unsigned long)ETH1->DMA_CH[0].DMACSR,
               (unsigned long)ETH1->DMA_CH[1].DMACSR, (unsigned long)ETH1->MACMDIOAR);
    }
}

static lan8742_Object_t phy;
static int32_t previous_link = INT32_MIN;
static unsigned link_read_step;
static uint32_t link_check_ms, mdio_started_ms;

static void mdio_read_start(uint32_t reg) {
    /* Exact read command from pinned HAL_ETH_ReadPHYRegister; retain CR/clock
     * fields. Only this foreground owner accesses MDIO after PHY init. */
    uint32_t value=ETH1->MACMDIOAR;
    MODIFY_REG(value,ETH_MACMDIOAR_PA,phy.DevAddr<<21);
    MODIFY_REG(value,ETH_MACMDIOAR_RDA,reg<<16);
    MODIFY_REG(value,ETH_MACMDIOAR_GOC,ETH_MACMDIOAR_GOC_1|ETH_MACMDIOAR_GOC_0);
    mdio_started_ms=HAL_GetTick();
    WRITE_REG(ETH1->MACMDIOAR,value|ETH_MACMDIOAR_GB);
}

static bool link_read_poll(int32_t *state) {
    uint32_t now=HAL_GetTick();
    if (link_read_step==0U) {
        if ((uint32_t)(now-link_check_ms)<ETH_E1_LINK_INTERVAL_MS) return false;
        link_check_ms=now;
        if ((ETH1->MACMDIOAR&ETH_MACMDIOAR_GB)!=0U) { failed=true; return false; }
        mdio_read_start(LAN8742_BSR); link_read_step=1U; return false;
    }
    if ((ETH1->MACMDIOAR&ETH_MACMDIOAR_GB)!=0U) {
        if ((uint32_t)(now-mdio_started_ms)>ETH_MDIO_BUS_TIMEOUT) {
            printf("[E2 PHY ERROR] MDIO timeout step=%u\n",link_read_step); failed=true;
        }
        return false;
    }
    uint32_t value=(uint16_t)ETH1->MACMDIODR;
    /* Same BSR-twice/BCR/PHYSCSR decisions as installed LAN8742_GetLinkState().
     * One completed register per call; RX remains serviceable while GB is set. */
    switch (link_read_step) {
    case 1: mdio_read_start(LAN8742_BSR); link_read_step=2U; return false;
    case 2:
        if ((value&LAN8742_BSR_LINK_STATUS)==0U) { *state=LAN8742_STATUS_LINK_DOWN; break; }
        mdio_read_start(LAN8742_BCR); link_read_step=3U; return false;
    case 3:
        if ((value&LAN8742_BCR_AUTONEGO_EN)!=0U) {
            mdio_read_start(LAN8742_PHYSCSR); link_read_step=4U; return false;
        }
        if ((value&LAN8742_BCR_SPEED_SELECT)!=0U)
            *state=(value&LAN8742_BCR_DUPLEX_MODE) ? LAN8742_STATUS_100MBITS_FULLDUPLEX : LAN8742_STATUS_100MBITS_HALFDUPLEX;
        else
            *state=(value&LAN8742_BCR_DUPLEX_MODE) ? LAN8742_STATUS_10MBITS_FULLDUPLEX : LAN8742_STATUS_10MBITS_HALFDUPLEX;
        break;
    default:
        if ((value&LAN8742_PHYSCSR_AUTONEGO_DONE)==0U) *state=LAN8742_STATUS_AUTONEGO_NOTDONE;
        else if ((value&LAN8742_PHYSCSR_HCDSPEEDMASK)==LAN8742_PHYSCSR_100BTX_FD) *state=LAN8742_STATUS_100MBITS_FULLDUPLEX;
        else if ((value&LAN8742_PHYSCSR_HCDSPEEDMASK)==LAN8742_PHYSCSR_100BTX_HD) *state=LAN8742_STATUS_100MBITS_HALFDUPLEX;
        else if ((value&LAN8742_PHYSCSR_HCDSPEEDMASK)==LAN8742_PHYSCSR_10BT_FD) *state=LAN8742_STATUS_10MBITS_FULLDUPLEX;
        else *state=LAN8742_STATUS_10MBITS_HALFDUPLEX;
        break;
    }
    link_read_step=0U; return true;
}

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
    uint32_t saved_phase=diag_phase;
    diag_phase=ETH_RX_DIAG_LINK;
    if (ethernetif_e1_failed()) {
        diag_phase=saved_phase; return false;
    }
    int32_t state;
    if (!link_read_poll(&state)) {
        diag_phase=saved_phase; return !ethernetif_e1_failed();
    }
    if (state < 0) {
        printf("[E1 PHY ERROR] link read rc=%ld\n", (long)state);
        failed = true;
        diag_phase=saved_phase; return false;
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
            diag_phase=saved_phase; return false;
        }
        if (state != previous_link) {
            printf("[E1 LINK] %s state=%ld\n", state == LAN8742_STATUS_LINK_DOWN ? "down" : "negotiating", (long)state);
        }
        previous_link = state;
        diag_phase=saved_phase; return !failed;
    }
    if (state != previous_link || !netif_is_link_up(netif)) {
        if (netif_is_link_up(netif)) {
            printf("[E1 LINK] negotiated mode changed; retain DMA storage and reset manually\n");
            failed = true;
            diag_phase=saved_phase; return false;
        }
        ETH_MACConfigTypeDef config = {0};
        if (HAL_ETH_GetMACConfig(&g_e1_eth, &config) != HAL_OK) {
            failed = true;
            diag_phase=saved_phase; return false;
        }
        config.Speed = speed;
        config.DuplexMode = duplex;
        netif_set_up(netif); /* Link is still down: no reports or RX DMA yet. */
        eth_e2_console_defer(); /* No synchronous UART once RX can run. */
        rx_start_call_ms=HAL_GetTick();
        if (HAL_ETH_SetMACConfig(&g_e1_eth, &config) != HAL_OK || HAL_ETH_Start_IT(&g_e1_eth) != HAL_OK) {
            printf("[E1 MAC ERROR] start/config failed error=0x%08lX\n", (unsigned long)g_e1_eth.ErrorCode);
            failed = true;
            diag_phase=saved_phase; return false;
        }
        netif_set_link_up(netif);
        /* Link-up gratuitous ARP only submits nonblocking TX. Both stack flags
         * are up before input, so early START/ARP packets can be delivered. */
        ethernetif_e1_poll(netif); /* Before UART or returning to service(). */
        printf("[E1 LINK] up speed=%uMbps duplex=%s\n", speed == ETH_SPEED_100M ? 100U : 10U,
               duplex == ETH_FULLDUPLEX_MODE ? "full" : "half");
    }
    previous_link = state;
    diag_phase=saved_phase; return !ethernetif_e1_failed();
}
