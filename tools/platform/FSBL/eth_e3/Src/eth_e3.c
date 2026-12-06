#include "eth_e3.h"
#include "e3_wire.h"
#include "main.h"
#include "eth_e1.h"
#include "eth_e1_config.h"
#include "eth_e2_console.h"
#include "eth_rx_diag.h"
#include "ethernetif_e1.h"
#include "lwip/init.h"
#include "lwip/etharp.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"

#include <stdio.h>

#define LEASE_MS 5000U

static struct netif interface;
static struct udp_pcb *udp;
static ip_addr_t host;
static bool closing, final_pending, network_ready, fault, have_capture;
static uint32_t nonce, last_control_ms, last_status_ms, last_arp_ms;
static uint32_t captured, previous_capture, sensor_missing, processed;
static uint32_t submitted, sent, udp_bytes, abandoned;
static uint32_t service_max_cycles, gap_max_cycles, transform_max_cycles, last_service;
static uint64_t service_cycles;
static e3_queue_t queue;
static unsigned next_fragment;
static bool fragment_pending, frame_prepared;
static uint8_t wire[DEPTH_HEADER_BYTES + DEPTH_FRAGMENT_BYTES];
extern I3C_HandleTypeDef hi3c1;

static uint32_t micros(uint64_t cycles) {
    return (uint32_t)(cycles / (SystemCoreClock / 1000000U));
}

static void terminal_console(void) {
    HAL_NVIC_DisableIRQ(ETH1_IRQn);
    eth_e2_console_stop();
    ethernetif_e2_dump_first_abnormal();
    if (network_ready || g_e1_eth.Instance == ETH1) {
        ethernetif_e1_diagnostics();
        eth_e1_security_dump();
    }
    printf("[E3 HEALTH] captured=%lu processed=%lu sensor_missing=%lu queue_drop=%lu "
           "queued=%u high_water=%u submitted=%lu sent=%lu service_max_us=%lu gap_max_us=%lu "
           "transform_max_us=%lu i3c_state=0x%lX i3c_error=0x%08lX\n",
           (unsigned long)captured, (unsigned long)processed, (unsigned long)sensor_missing,
           (unsigned long)queue.dropped, queue.count, queue.high_water, (unsigned long)submitted,
           (unsigned long)sent, (unsigned long)micros(service_max_cycles),
           (unsigned long)micros(gap_max_cycles), (unsigned long)micros(transform_max_cycles),
           (unsigned long)HAL_I3C_GetState(&hi3c1), (unsigned long)HAL_I3C_GetError(&hi3c1));
}

_Noreturn void eth_e1_assert(const char *message) {
    terminal_console();
    printf("[E3 STOP] %s\n", message);
    for (;;) HAL_Delay(1000);
}

void eth_e3_sensor_error(void) {
    terminal_console();
    printf("[E3 SENSOR ERROR] processed=%lu captured=%lu\n",
           (unsigned long)processed, (unsigned long)captured);
}

bool eth_e3_failed(void) {
    return fault || ethernetif_e1_failed() || eth_e2_console_failed();
}

void eth_e3_capture_counter(uint32_t id) {
    if (have_capture) {
        uint32_t delta = id - previous_capture;
        if (delta == 0 || delta >= UINT32_C(0x80000000)) {
            printf("[E3 SENSOR ERROR] frame counter previous=%lu current=%lu\n",
                   (unsigned long)previous_capture, (unsigned long)id);
            fault = true;
        } else {
            sensor_missing += delta - 1U;
        }
    }
    previous_capture = id;
    have_capture = true;
    ++captured;
}

void eth_e3_offer(const float *values, uint32_t frame_id, uint64_t timestamp_us) {
    if (!values) {
        fault = true;
        printf("[E3 SENSOR ERROR] completed depth stream unavailable\n");
        return;
    }
    ++processed;
    if (nonce && !closing && !eth_e3_failed())
        e3_offer(&queue, values, frame_id, timestamp_us);
}

void eth_e3_transform_time(uint32_t cycles) {
    if (cycles > transform_max_cycles) transform_max_cycles = cycles;
}

static void control_received(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                             const ip_addr_t *source, u16_t port) {
    (void)arg;
    (void)pcb;
    if (!p) return;
    uint8_t command[24];
    unsigned kind;
    uint32_t session;
    if (port == ETH_E1_DEST_PORT && ip_addr_cmp(source, &host) &&
        p->tot_len == sizeof command && pbuf_copy_partial(p, command, sizeof command, 0) == sizeof command &&
        e3_control(command, &session, &kind)) {
        if (kind == 1 && !nonce) {
            nonce = session;
            submitted = sent = udp_bytes = abandoned = 0;
            queue.dropped = queue.high_water = 0;
            last_status_ms = last_arp_ms = HAL_GetTick() - 1000U;
            last_control_ms = HAL_GetTick();
            printf("[E3 SESSION] id=%08lX\n", (unsigned long)nonce);
        } else if (session == nonce && !closing) {
            if (kind == 1) last_control_ms = HAL_GetTick();
            if (kind == 3) {
                closing = true;
                last_control_ms = HAL_GetTick(); /* Bound graceful drain. */
            }
        }
    }
    pbuf_free(p);
}

void eth_e3_network_init(void) {
    if (!eth_e1_security_configure()) eth_e1_assert("ETH security configuration");
    eth_e1_memory_initialize();
    lwip_init();
    ip4_addr_t address, mask, gateway;
    ip4_addr_set_zero(&gateway);
    if (!ip4addr_aton(ETH_E1_BOARD_IPV4, &address) || !ip4addr_aton(ETH_E1_NETMASK, &mask) ||
        !ip4addr_aton(ETH_E1_HOST_IPV4, &host)) eth_e1_assert("static addresses");
    if (!netif_add(&interface, &address, &mask, &gateway, NULL, ethernetif_e1_init, ethernet_input))
        eth_e1_assert("MAC/PHY init");
    netif_set_default(&interface);
    udp = udp_new();
    if (!udp || udp_bind(udp, IP_ADDR_ANY, ETH_E1_SOURCE_PORT) != ERR_OK)
        eth_e1_assert("UDP bind");
    udp_recv(udp, control_received, NULL);
    network_ready = true;
    printf("[E3] 54x42 ZF32 continuous, two snapshot slots, waiting for VL9C v2 START\n");
}

static bool peer_known(void) {
    struct eth_addr *mac;
    const ip4_addr_t *ip;
    return etharp_find_addr(&interface, ip_2_ip4(&host), &mac, &ip) >= 0;
}

static bool send_packet(size_t size) {
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)size, PBUF_RAM);
    if (!p) {
        fault = true;
        return false;
    }
    err_t rc = pbuf_take(p, wire, (u16_t)size);
    if (rc == ERR_OK) rc = udp_sendto(udp, p, &host, ETH_E1_DEST_PORT);
    pbuf_free(p); /* linkoutput copied bytes into its persistent DMA-owned slot. */
    /* lwIP may submit an ARP refresh immediately before the data packet. The
     * adapter then returns ERR_MEM for the unsubmitted data. Retain its index. */
    if (rc == ERR_MEM && !eth_e3_failed() && !ethernetif_e2_tx_idle()) return false;
    if (rc != ERR_OK) {
        printf("[E3 TX ERROR] rc=%d\n", (int)rc);
        fault = true;
        return false;
    }
    return true;
}

static void send_status(uint32_t now, bool final) {
    uint32_t dma_counters[3];
    eth_e3_dma_counters(dma_counters);
    const uint32_t fields[E3_STATUS_FIELDS] = {
        now, captured, sensor_missing, processed, queue.dropped,
        submitted, sent, udp_bytes, queue.high_water, micros(service_max_cycles),
        micros(gap_max_cycles), micros(service_cycles), micros(transform_max_cycles),
        HAL_ETH_GetError(&g_e1_eth), HAL_ETH_GetDMAError(&g_e1_eth), HAL_ETH_GetMACError(&g_e1_eth),
        dma_counters[0], dma_counters[1], dma_counters[2], abandoned
    };
    e3_status(wire, nonce, final, fields);
    if (send_packet(E3_STATUS_BYTES)) {
        last_status_ms = now;
        final_pending = final;
    }
}

static void end_session(void) {
    abandoned += queue.count;
    while (e3_front(&queue)) e3_pop(&queue);
    printf("[E3 SESSION END] id=%08lX captured=%lu processed=%lu sensor_missing=%lu "
           "queue_drop=%lu submitted=%lu sent=%lu abandoned=%lu gap_us=%lu\n",
           (unsigned long)nonce, (unsigned long)captured, (unsigned long)processed,
           (unsigned long)sensor_missing, (unsigned long)queue.dropped, (unsigned long)submitted,
           (unsigned long)sent, (unsigned long)abandoned, (unsigned long)micros(gap_max_cycles));
    nonce = 0;
    next_fragment = 0;
    closing = final_pending = fragment_pending = frame_prepared = false;
}

static void send_step(uint32_t now) {
    if (!nonce || !ethernetif_e2_tx_idle()) return;
    if (fragment_pending) {
        fragment_pending = false;
        if (++next_fragment == DEPTH_FRAGMENTS) {
            e3_pop(&queue);
            next_fragment = 0;
            frame_prepared = false;
            ++sent;
        }
    }
    if (final_pending || (uint32_t)(now - last_control_ms) >= LEASE_MS) {
        end_session();
        return;
    }
    if (!peer_known()) {
        if ((uint32_t)(now - last_arp_ms) >= 1000U) {
            last_arp_ms = now;
            if (etharp_request(&interface, ip_2_ip4(&host)) != ERR_OK) fault = true;
        }
        return;
    }
    e3_frame_t *frame = e3_front(&queue);
    if ((closing && !frame) || (uint32_t)(now - last_status_ms) >= 1000U) {
        send_status(now, closing && !frame);
        return;
    }
    if (!frame) return;
    if (!frame_prepared) {
        frame->crc = e3_crc32(frame->samples, DEPTH_FRAME_BYTES);
        frame_prepared = true;
        return; /* Give RX another service point after the full-frame CRC. */
    }
    uint32_t seq = submitted + (next_fragment == 0U);
    size_t size = e3_fragment(frame, nonce, seq, next_fragment, wire);
    if (!size) {
        fault = true;
        return;
    }
    if (!send_packet(size)) return;
    submitted = seq;
    udp_bytes += size;
    fragment_pending = true;
}

void eth_e3_service(void) {
    if (!network_ready || eth_e3_failed()) return;
    const uint32_t start = DWT->CYCCNT;
    if (last_service) {
        uint32_t gap = start - last_service;
        if (gap > gap_max_cycles) gap_max_cycles = gap;
    }
    last_service = start;
    if (!ethernetif_e1_link_poll(&interface)) fault = true;
    ethernetif_e2_tx_poll();
    ethernetif_e1_poll(&interface);
    if (!eth_e3_failed()) sys_check_timeouts();
    if (!eth_e3_failed() && netif_is_link_up(&interface)) send_step(HAL_GetTick());
    eth_e2_console_poll();
    uint32_t cycles = DWT->CYCCNT - start;
    service_cycles += cycles;
    if (cycles > service_max_cycles) service_max_cycles = cycles;
}

_Noreturn void eth_e3_run(bool memory_ok) {
    eth_e1_memory_log();
    if (!memory_ok || (SCB->CCR & SCB_CCR_DC_Msk) == 0U) eth_e1_assert("MPU/cache setup");
    vl53l9_e3_stream();
    eth_e1_assert("unexpected stream return");
}
