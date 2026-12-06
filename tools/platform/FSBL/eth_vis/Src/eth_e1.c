#include "main.h"
#include "eth_e1.h"
#include "eth_e1_config.h"
#include "ethernetif_e1.h"
#include "lwip/init.h"
#include "lwip/etharp.h"
#include "lwip/ip4_addr.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"
#include <stdio.h>
#include <string.h>

static struct netif interface;
static ip_addr_t host_address;
static uint32_t udp_sent, host_acks;
extern TIM_HandleTypeDef htim14;

_Static_assert(sizeof(ETH_E1_TEST_PAYLOAD) - 1U == 18U, "E1 payload changed");

_Noreturn void eth_e1_assert(const char *message) {
    printf("[E1 STOP] %s; ToF remains in reset. Inspect first error, then reset manually.\n", message);
    HAL_NVIC_DisableIRQ(ETH1_IRQn);
    for (;;) {
        HAL_Delay(1000);
    }
}

static void receive_ack(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *source, u16_t port) {
    (void)arg;
    (void)pcb;
    if (p != NULL) {
        if (port == ETH_E1_DEST_PORT && ip_addr_cmp(source, &host_address) &&
            p->tot_len == sizeof(ETH_E1_ACK_PAYLOAD) - 1U &&
            pbuf_memcmp(p, 0, ETH_E1_ACK_PAYLOAD, sizeof(ETH_E1_ACK_PAYLOAD) - 1U) == 0) {
            ++host_acks;
            printf("[E1 UDP] host_ack=%lu (Ubuntu receiver confirmed exact payload)\n", (unsigned long)host_acks);
        }
        pbuf_free(p);
    }
}

static void send_test(struct udp_pcb *pcb) {
    struct eth_addr *mac;
    const ip4_addr_t *entry;
    if (etharp_find_addr(&interface, ip_2_ip4(&host_address), &mac, &entry) < 0) {
        err_t result = etharp_request(&interface, ip_2_ip4(&host_address));
        printf("[E1 ARP] waiting for %s request_rc=%d\n", ETH_E1_HOST_IPV4, (int)result);
        return;
    }
    struct pbuf *packet = pbuf_alloc(PBUF_TRANSPORT, sizeof(ETH_E1_TEST_PAYLOAD) - 1U, PBUF_RAM);
    if (packet == NULL) {
        eth_e1_assert("UDP pbuf pool/heap exhausted");
    }
    err_t result = pbuf_take(packet, ETH_E1_TEST_PAYLOAD, sizeof(ETH_E1_TEST_PAYLOAD) - 1U);
    if (result == ERR_OK) {
        result = udp_sendto(pcb, packet, &host_address, ETH_E1_DEST_PORT);
    }
    pbuf_free(packet); /* DMA uses its own persistent bounce buffer, never this pbuf. */
    if (result == ERR_OK) {
        ++udp_sent;
    }
    printf("[E1 UDP] send=%lu rc=%d bytes=18 dst=%s:%u payload=%s (delivery requires host ACK)\n",
           (unsigned long)udp_sent, (int)result, ETH_E1_HOST_IPV4, ETH_E1_DEST_PORT, ETH_E1_TEST_PAYLOAD);
}

_Noreturn void eth_e1_run(bool memory_ok) {
    printf("\n[E1] ETH1/LAN8742/lwIP raw UDP ONLY; no ToF/DAA/streaming\n");
    eth_e1_memory_log();
    printf("[E1 ToF] XSHUT=%u TIM14 PSC=%lu ARR=%lu CCR1=%lu; clock remains enabled\n",
           (unsigned)HAL_GPIO_ReadPin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin),
           (unsigned long)htim14.Instance->PSC, (unsigned long)htim14.Instance->ARR,
           (unsigned long)htim14.Instance->CCR1);
    if (!memory_ok) {
        eth_e1_assert("MPU was already active or cannot support the isolated map; use reset/RAM boot");
    }
    if ((SCB->CCR & SCB_CCR_DC_Msk) == 0U) {
        eth_e1_assert("D-cache is unexpectedly disabled");
    }
    if (HAL_GPIO_ReadPin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin) != GPIO_PIN_RESET) {
        eth_e1_assert("PD8 XSHUT did not remain low");
    }
    if (!eth_e1_security_configure()) {
        eth_e1_assert("ETH security readback mismatch; no memory firewall changes attempted");
    }
    printf("[E1 MEM] initializing reserved NOLOAD descriptor/packet storage\n");
    eth_e1_memory_initialize();
    lwip_init();
    ip4_addr_t address, mask, gateway;
    ip4_addr_set_zero(&gateway);
    if (!ip4addr_aton(ETH_E1_BOARD_IPV4, &address) || !ip4addr_aton(ETH_E1_NETMASK, &mask) ||
        !ipaddr_aton(ETH_E1_HOST_IPV4, &host_address)) {
        eth_e1_assert("invalid E1 static IPv4 configuration");
    }
    if (netif_add(&interface, &address, &mask, &gateway, NULL, ethernetif_e1_init, ethernet_input) == NULL) {
        ethernetif_e1_diagnostics();
        eth_e1_security_dump();
        eth_e1_assert("Ethernet/PHY initialization failed");
    }
    netif_set_default(&interface);
    struct udp_pcb *pcb = udp_new();
    if (pcb == NULL || udp_bind(pcb, IP_ADDR_ANY, ETH_E1_SOURCE_PORT) != ERR_OK) {
        eth_e1_assert("UDP creation/bind failed");
    }
    udp_recv(pcb, receive_ack, NULL);
    printf("[E1 IP] static=%s mask=%s gateway=none host=%s UDP=%u->%u lwIP=%s NO_SYS=1\n",
           ETH_E1_BOARD_IPV4, ETH_E1_NETMASK, ETH_E1_HOST_IPV4,
           ETH_E1_SOURCE_PORT, ETH_E1_DEST_PORT, LWIP_VERSION_STRING);
    printf("[E1 CLOCK] expected PHY REF_CLK=50MHz input PF7; TIM14/PG2 unchanged\n");
    uint32_t now = HAL_GetTick();
    uint32_t last_link = now - ETH_E1_LINK_INTERVAL_MS;
    uint32_t last_send = now - ETH_E1_SEND_INTERVAL_MS;
    uint32_t last_status = now;
    for (;;) {
        if (ethernetif_e1_failed()) {
            ethernetif_e1_diagnostics();
            eth_e1_security_dump();
            eth_e1_assert("MAC/DMA/IP failure; uncertain TX storage quarantined until reset");
        }
        ethernetif_e1_poll(&interface);
        sys_check_timeouts();
        now = HAL_GetTick();
        if ((uint32_t)(now - last_link) >= ETH_E1_LINK_INTERVAL_MS) {
            last_link = now;
            if (!ethernetif_e1_link_poll(&interface)) {
                ethernetif_e1_diagnostics();
                eth_e1_security_dump();
                eth_e1_assert("link maintenance failed");
            }
        }
        if (netif_is_link_up(&interface) && (uint32_t)(now - last_send) >= ETH_E1_SEND_INTERVAL_MS) {
            last_send = now;
            send_test(pcb);
        }
        if ((uint32_t)(now - last_status) >= 5000U) {
            last_status = now;
            printf("[E1 STATUS] link=%u udp_sent=%lu host_acks=%lu XSHUT=%u\n",
                   (unsigned)netif_is_link_up(&interface), (unsigned long)udp_sent,
                   (unsigned long)host_acks,
                   (unsigned)HAL_GPIO_ReadPin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin));
            ethernetif_e1_diagnostics();
        }
        HAL_Delay(1);
    }
}
