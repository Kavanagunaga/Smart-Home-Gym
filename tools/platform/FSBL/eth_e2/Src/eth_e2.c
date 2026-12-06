/* E2 only: complete/stop ranging BEFORE initializing the validated E1 network. */
#include "main.h"
#include "eth_e2.h"
#include "eth_e1_config.h"
#include "ethernetif_e1.h"
#include "eth_rx_diag.h"
#include "eth_e2_console.h"
#include "lwip/init.h"
#include "lwip/etharp.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"
#include <stdio.h>
#include <string.h>

depth_snapshot_t g_e2_snapshot;
bool g_e2_sensor_stopped;
static struct netif interface;
static ip_addr_t host;
static uint32_t session_id;
static bool host_ack;
static uint8_t packet[DEPTH_HEADER_BYTES+DEPTH_FRAGMENT_BYTES];
extern I3C_HandleTypeDef hi3c1;
extern TIM_HandleTypeDef htim14;

uint32_t eth_e2_center_bits(void) {
    uint32_t bits;
    memcpy(&bits,&g_e2_snapshot.values[(DEPTH_HEIGHT/2U)*DEPTH_WIDTH+DEPTH_WIDTH/2U],4);
    return bits;
}

_Noreturn void eth_e1_assert(const char *message) {
    /* Terminal containment only; never return to networking or reuse DMA storage. */
    HAL_NVIC_DisableIRQ(ETH1_IRQn);
    eth_e2_console_stop();
    ethernetif_e2_dump_first_abnormal();
    printf("[E2 STOP] %s; no further frame/capture attempts. Reset manually.\n",message);
    for (;;) HAL_Delay(1000);
}

static void receive_control(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                            const ip_addr_t *source, u16_t port) {
    (void)arg; (void)pcb;
    if (p==NULL) return;
    if (p->tot_len==24 && ip_addr_cmp(source,&host) && port==ETH_E1_DEST_PORT) {
        uint8_t wire[24]; uint32_t session,frame,crc;
        if (pbuf_copy_partial(p,wire,24,0)==24) {
            if (session_id==0 && depth_control_decode(wire,24,1,&session,&frame,&crc)) {
                session_id=session;
                printf("[E2 SESSION] host-selected=%08lX\n",(unsigned long)session_id);
            } else if (session_id!=0 && depth_control_decode(wire,24,2,&session,&frame,&crc) &&
                       session==session_id && frame==g_e2_snapshot.frame_id && crc==g_e2_snapshot.frame_crc) {
                host_ack=true;
            }
        }
    }
    pbuf_free(p);
}

static void service(void) {
    /* Incremental MDIO; startup also polls RX before returning. */
    if (!ethernetif_e1_link_poll(&interface)) {
        ethernetif_e1_diagnostics(); eth_e1_security_dump(); eth_e1_assert("link failure");
    }
    ethernetif_e1_poll(&interface);
    ethernetif_e2_tx_poll();
    sys_check_timeouts(); /* May transmit ARP/ICMP; NEVER called during acquisition. */
    ethernetif_e1_poll(&interface);
    eth_e2_console_poll();
    if (eth_e2_console_failed()) eth_e1_assert("UART diagnostic queue overflow");
    if (ethernetif_e1_failed()) {
        ethernetif_e1_diagnostics(); eth_e1_security_dump();
        eth_e1_assert("MAC/DMA/IP error; uncertain storage retained until reset");
    }
}

static void wait_tx_idle(void) {
    /* E2 one-shot only; never called from linkoutput or a lwIP callback. */
    while (!ethernetif_e2_tx_idle()) service();
}

_Noreturn void eth_e2_run(bool memory_ok) {
    printf("\n[E2] ONE real 54x42 ZF32 frame; Ethernet starts only after checked sensor stop\n");
    eth_e1_memory_log();
    if (!memory_ok || (SCB->CCR&SCB_CCR_DC_Msk)==0U) eth_e1_assert("MPU/cache setup mismatch");
    vl53l9_e2_capture();
    if (!g_e2_sensor_stopped || !g_e2_snapshot.ready) eth_e1_assert("no stopped, completed snapshot");
    /* No ETH clocks, IRQ, polling or blocking TX were started during ToF activity. */
    if (!eth_e1_security_configure()) eth_e1_assert("ETH security mismatch");
    eth_e1_memory_initialize();
    lwip_init();
    ip4_addr_t address,mask,gateway;
    ip4_addr_set_zero(&gateway);
    if (!ip4addr_aton(ETH_E1_BOARD_IPV4,&address) || !ip4addr_aton(ETH_E1_NETMASK,&mask) ||
        !ipaddr_aton(ETH_E1_HOST_IPV4,&host)) eth_e1_assert("invalid static IPv4");
    if (netif_add(&interface,&address,&mask,&gateway,NULL,ethernetif_e1_init,ethernet_input)==NULL) {
        ethernetif_e1_diagnostics(); eth_e1_security_dump(); eth_e1_assert("Ethernet/PHY init failed");
    }
    netif_set_default(&interface);
    struct udp_pcb *pcb=udp_new();
    if (pcb==NULL || udp_bind(pcb,IP_ADDR_ANY,ETH_E1_SOURCE_PORT)!=ERR_OK) eth_e1_assert("UDP bind failed");
    udp_recv(pcb,receive_control,NULL);
    printf("[E2 WAIT] host=%s:%u board=%s:%u; waiting for CRC-checked START, max 60s\n",
           ETH_E1_HOST_IPV4,ETH_E1_DEST_PORT,ETH_E1_BOARD_IPV4,ETH_E1_SOURCE_PORT);
    uint32_t start=HAL_GetTick();
    while (session_id==0) {
        service();
        if ((uint32_t)(HAL_GetTick()-start)>=60000U) eth_e1_assert("host START/link timeout; snapshot retained");
    }
    struct eth_addr *mac; const ip4_addr_t *entry;
    uint32_t last_arp=HAL_GetTick()-1000U; start=HAL_GetTick();
    while (!netif_is_link_up(&interface) || etharp_find_addr(&interface,ip_2_ip4(&host),&mac,&entry)<0) {
        service();
        if ((uint32_t)(HAL_GetTick()-last_arp)>=1000U && netif_is_link_up(&interface)) {
            last_arp=HAL_GetTick();
            wait_tx_idle();
            if (etharp_request(&interface,ip_2_ip4(&host))!=ERR_OK) eth_e1_assert("ARP submission failed");
        }
        if ((uint32_t)(HAL_GetTick()-start)>=5000U) eth_e1_assert("host ARP timeout");
    }
    for (unsigned i=0;i<DEPTH_FRAGMENTS;++i) {
        wait_tx_idle();
        size_t length=depth_packet_encode(&g_e2_snapshot,session_id,i,packet,sizeof packet);
        if (length==0) eth_e1_assert("packet encode failed");
        struct pbuf *p=pbuf_alloc(PBUF_TRANSPORT,(u16_t)length,PBUF_RAM);
        if (p==NULL) eth_e1_assert("UDP allocation failed");
        err_t rc=pbuf_take(p,packet,length);
        if (rc==ERR_OK) rc=udp_sendto(pcb,p,&host,ETH_E1_DEST_PORT);
        pbuf_free(p); /* E2 adapter copies to persistent DMA-owned bounce storage. */
        printf("[E2 TX] frame=%lu fragment=%u/%u offset=%u payload=%u rc=%d\n",
               (unsigned long)g_e2_snapshot.frame_id,i,DEPTH_FRAGMENTS,i*DEPTH_FRAGMENT_BYTES,
               (unsigned)(length-DEPTH_HEADER_BYTES),(int)rc);
        if (rc!=ERR_OK) {
            ethernetif_e1_diagnostics(); eth_e1_security_dump(); eth_e1_assert("one-shot send failed; no retry");
        }
        service();
    }
    wait_tx_idle(); /* Verify final DMA completion before DONE. */
    start=HAL_GetTick();
    while (!host_ack) {
        service();
        if ((uint32_t)(HAL_GetTick()-start)>=10000U) eth_e1_assert("no host frame-CRC ACK; no retransmit");
    }
    printf("[E2 DONE] session=%08lX frame=%lu crc32=%08lX host_ack=1 fragments=8 bytes=9072 sensor_stopped=1\n",
           (unsigned long)session_id,(unsigned long)g_e2_snapshot.frame_id,(unsigned long)g_e2_snapshot.frame_crc);
    ethernetif_e1_diagnostics();
    printf("[E2 PRESERVED] I3C1_state=0x%lX error=0x%08lX dcache=%u TIM14_PSC=%lu ARR=%lu CCR1=%lu\n",
           (unsigned long)HAL_I3C_GetState(&hi3c1),(unsigned long)HAL_I3C_GetError(&hi3c1),
           (unsigned)((SCB->CCR&SCB_CCR_DC_Msk)!=0U),(unsigned long)htim14.Instance->PSC,
           (unsigned long)htim14.Instance->ARR,(unsigned long)htim14.Instance->CCR1);
    for (;;) service(); /* No new capture, snapshot or frame datagrams. */
}
