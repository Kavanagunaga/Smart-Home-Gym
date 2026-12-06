/* Dual transport for the E2/E3 nonblocking Ethernet adapter. */
#include "eth_dual.h"
#include "dual_ranging.h"
#include "eth_e1.h"
#include "eth_e1_config.h"
#include "eth_e2_console.h"
#include "eth_e3.h" /* adapter's existing DMA health accessor */
#include "eth_rx_diag.h"
#include "ethernetif_e1.h"
#include "main.h"
#include "vl53l9.h"
#include "lwip/etharp.h"
#include "lwip/init.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"

#include <stdio.h>

#define LEASE_MS 5000U
#define STATUS_MS 1000U
#define SENSOR_COUNT 2U
#define NO_SENSOR SENSOR_COUNT

typedef struct {
    e3_queue_t queue;
    uint32_t captured, gaps, processed;
    uint32_t submitted, sent, bytes, abandoned;
    uint32_t status_ms;
} stream_t;

static stream_t streams[SENSOR_COUNT];
static struct netif interface;
static struct udp_pcb *udp;
static ip_addr_t host;
static uint32_t nonce, last_control_ms, last_arp_ms;
static bool ready, fault, closing;
static unsigned final_mask, cursor, active_sensor = NO_SENSOR, fragment_index;
static bool fragment_pending, frame_prepared;
static uint8_t wire[DEPTH_HEADER_BYTES + DEPTH_FRAGMENT_BYTES];
static uint32_t service_max_cycles, gap_max_cycles, transform_max_cycles, last_service;
static uint64_t service_cycles;
extern I3C_HandleTypeDef hi3c1, hi3c2;

static uint32_t micros(uint64_t cycles)
{
    return (uint32_t)(cycles / (SystemCoreClock / 1000000U));
}

static bool failed(void)
{
    return fault || ethernetif_e1_failed() || eth_e2_console_failed();
}

void eth_dual_contain(void)
{
    HAL_NVIC_DisableIRQ(ETH1_IRQn);
    eth_e2_console_stop();
    if (g_e1_eth.Instance == ETH1) {
        ethernetif_e1_diagnostics();
        eth_e1_security_dump();
    }
    printf("[DUAL ETH STOP] i3c2_state=0x%lX i3c2_error=0x%08lX i3c1_state=0x%lX i3c1_error=0x%08lX\n",
           (unsigned long)hi3c2.State, (unsigned long)hi3c2.ErrorCode,
           (unsigned long)hi3c1.State, (unsigned long)hi3c1.ErrorCode);
    /* Terminal path: DMA descriptors and buffers remain reserved until reset. */
}

_Noreturn void eth_e1_assert(const char *reason)
{
    dual_require(DUAL_BOARD, reason, VL53L9_ERROR_INTERNAL);
    for (;;) __WFI();
}

void eth_dual_capture(unsigned sensor, uint32_t gaps)
{
    ++streams[sensor].captured;
    streams[sensor].gaps += gaps;
}

void eth_dual_offer(unsigned sensor, const float *depth, uint32_t frame, uint64_t stamp_us)
{
    stream_t *s = &streams[sensor];
    ++s->processed;
    if (nonce && !closing && !failed()) {
        e3_offer(&s->queue, depth, frame, stamp_us);
    }
}

void eth_dual_transform_profile(uint32_t cycles)
{
    if (cycles > transform_max_cycles) transform_max_cycles = cycles;
}

static void control_received(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                             const ip_addr_t *source, u16_t port)
{
    (void)arg;
    (void)pcb;
    if (!p) return;
    uint8_t command[24];
    uint32_t session;
    unsigned kind;
    if (port == ETH_E1_DEST_PORT && ip_addr_cmp(source, &host) &&
        p->tot_len == sizeof command && pbuf_copy_partial(p, command, sizeof command, 0) == sizeof command &&
        e3_control(command, &session, &kind)) {
        uint32_t now = HAL_GetTick();
        if (kind == 1 && !nonce) {
            nonce = session;
            for (unsigned id = 0; id < SENSOR_COUNT; ++id) {
                stream_t *s = &streams[id];
                s->submitted = s->sent = s->bytes = s->abandoned = 0;
                s->queue.dropped = s->queue.high_water = 0;
                s->status_ms = now - STATUS_MS;
            }
            last_arp_ms = now - STATUS_MS;
            last_control_ms = now;
            printf("[DUAL ETH SESSION] id=%08lX\n", (unsigned long)nonce);
        } else if (session == nonce && !closing) {
            last_control_ms = now;
            closing = kind == 3;
        }
    }
    pbuf_free(p);
}

void eth_dual_network_init(void)
{
    if (!eth_e1_security_configure()) eth_e1_assert("ETH security");
    eth_e1_memory_initialize();
    lwip_init();
    ip4_addr_t address, mask, gateway;
    ip4_addr_set_zero(&gateway);
    if (!ip4addr_aton(ETH_E1_BOARD_IPV4, &address) || !ip4addr_aton(ETH_E1_NETMASK, &mask) ||
        !ip4addr_aton(ETH_E1_HOST_IPV4, &host)) eth_e1_assert("ETH static addresses");
    if (!netif_add(&interface, &address, &mask, &gateway, NULL, ethernetif_e1_init, ethernet_input))
        eth_e1_assert("ETH MAC/PHY init");
    netif_set_default(&interface);
    udp = udp_new();
    if (!udp || udp_bind(udp, IP_ADDR_ANY, ETH_E1_SOURCE_PORT) != ERR_OK)
        eth_e1_assert("ETH UDP bind");
    udp_recv(udp, control_received, NULL);
    ready = true;
#ifdef DUAL_I3C2_CN2
    puts("[DUAL ETH] VL9D/VL9S v3, B=0 CN2 I3C2, A=1 Arduino I3C1, awaiting VL9C v2 START");
#else
    puts("[DUAL ETH] VL9D/VL9S v3, B=0 CN6 I3C2, A=1 Arduino I3C1, awaiting VL9C v2 START");
#endif
}

static bool send_packet(size_t size)
{
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)size, PBUF_RAM);
    if (!p) {
        fault = true;
        return false;
    }
    err_t rc = pbuf_take(p, wire, (u16_t)size);
    if (rc == ERR_OK) rc = udp_sendto(udp, p, &host, ETH_E1_DEST_PORT);
    pbuf_free(p);
    /* An ARP refresh may take the TX slot. Retain the same fragment index. */
    if (rc == ERR_MEM && !failed() && !ethernetif_e2_tx_idle()) return false;
    if (rc != ERR_OK) {
        printf("[DUAL ETH TX ERROR] rc=%d\n", (int)rc);
        fault = true;
        return false;
    }
    return true;
}

static void send_status(unsigned sensor, uint32_t now, bool final)
{
    stream_t *s = &streams[sensor];
    uint32_t dma_counters[3];
    eth_e3_dma_counters(dma_counters);
    const uint32_t fields[E3_STATUS_FIELDS] = {
        now, s->captured, s->gaps, s->processed, s->queue.dropped,
        s->submitted, s->sent, s->bytes, s->queue.high_water, micros(service_max_cycles),
        micros(gap_max_cycles), micros(service_cycles), micros(transform_max_cycles),
        HAL_ETH_GetError(&g_e1_eth), HAL_ETH_GetDMAError(&g_e1_eth), HAL_ETH_GetMACError(&g_e1_eth),
        dma_counters[0], dma_counters[1], dma_counters[2], s->abandoned
    };
    dual_status(wire, sensor, nonce, final, fields);
    if (send_packet(DUAL_STATUS_BYTES)) {
        s->status_ms = now;
        if (final) final_mask |= 1U << sensor;
    }
}

static void end_session(void)
{
    for (unsigned id = 0; id < SENSOR_COUNT; ++id) {
        stream_t *s = &streams[id];
        s->abandoned += s->queue.count;
        while (e3_front(&s->queue)) e3_pop(&s->queue);
        printf("[DUAL ETH END] id=%u session=%08lX captured=%lu processed=%lu gaps=%lu "
               "queue_drop=%lu submitted=%lu sent=%lu abandoned=%lu gap_max_us=%lu\n",
               id, (unsigned long)nonce, (unsigned long)s->captured, (unsigned long)s->processed,
               (unsigned long)s->gaps, (unsigned long)s->queue.dropped, (unsigned long)s->submitted,
               (unsigned long)s->sent, (unsigned long)s->abandoned, (unsigned long)micros(gap_max_cycles));
    }
    nonce = final_mask = cursor = fragment_index = 0;
    active_sensor = NO_SENSOR;
    closing = fragment_pending = frame_prepared = false;
}

static void send_step(uint32_t now)
{
    if (!nonce || !ethernetif_e2_tx_idle()) return;
    if (fragment_pending) {
        fragment_pending = false;
        if (++fragment_index == DEPTH_FRAGMENTS) {
            stream_t *s = &streams[active_sensor];
            e3_pop(&s->queue);
            ++s->sent;
            cursor = (active_sensor + 1U) % SENSOR_COUNT;
            active_sensor = NO_SENSOR;
            fragment_index = 0;
            frame_prepared = false;
        }
    }
    if (final_mask == (1U << SENSOR_COUNT) - 1U || (uint32_t)(now - last_control_ms) >= LEASE_MS) {
        end_session();
        return;
    }

    struct eth_addr *mac;
    const ip4_addr_t *ip;
    if (etharp_find_addr(&interface, ip_2_ip4(&host), &mac, &ip) < 0) {
        if ((uint32_t)(now - last_arp_ms) >= STATUS_MS) {
            last_arp_ms = now;
            if (etharp_request(&interface, ip_2_ip4(&host)) != ERR_OK) fault = true;
        }
        return;
    }

    const bool drained = closing && !streams[0].queue.count && !streams[1].queue.count;
    for (unsigned id = 0; id < SENSOR_COUNT; ++id) {
        if ((drained && !(final_mask & (1U << id))) ||
            (!closing && (uint32_t)(now - streams[id].status_ms) >= STATUS_MS)) {
            send_status(id, now, drained);
            return;
        }
    }
    if (active_sensor == NO_SENSOR) {
        if (streams[cursor].queue.count) active_sensor = cursor;
        else if (streams[1U-cursor].queue.count) active_sensor = 1U-cursor;
        else return;
    }

    stream_t *s = &streams[active_sensor];
    e3_frame_t *frame = e3_front(&s->queue);
    if (!frame_prepared) {
        frame->crc = e3_crc32(frame->samples, DEPTH_FRAME_BYTES);
        frame_prepared = true;
        return; /* Poll RX again before sending the first fragment. */
    }
    uint32_t seq = s->submitted + (fragment_index == 0U);
    size_t size = dual_fragment(frame, active_sensor, nonce, seq, fragment_index, wire);
    if (!size) {
        fault = true;
        return;
    }
    if (!send_packet(size)) return;
    s->submitted = seq;
    s->bytes += size;
    fragment_pending = true;
}

void eth_dual_service(void)
{
    if (!ready) return;
    uint32_t start = DWT->CYCCNT;
    uint32_t gap = start - last_service;
    if (last_service && gap > gap_max_cycles) gap_max_cycles = gap;
    last_service = start;
    if (!failed() && !ethernetif_e1_link_poll(&interface)) fault = true;
    if (!failed()) ethernetif_e2_tx_poll();
    if (!failed()) ethernetif_e1_poll(&interface);
    if (!failed()) sys_check_timeouts();
    if (!failed() && netif_is_link_up(&interface)) send_step(HAL_GetTick());
    if (failed()) eth_e1_assert("ETH foreground service");
    eth_e2_console_poll();
    uint32_t cycles = DWT->CYCCNT - start;
    service_cycles += cycles;
    if (cycles > service_max_cycles) service_max_cycles = cycles;
}

void eth_dual_delay(uint32_t ms)
{
    if (!ready) {
        HAL_Delay(ms);
        return;
    }
    /* Retain HAL_Delay's minimum-wait calculation, servicing the network while waiting. */
    uint32_t start = HAL_GetTick();
    if (ms < HAL_MAX_DELAY) ms += (uint32_t)HAL_GetTickFreq();
    while ((uint32_t)(HAL_GetTick() - start) < ms) eth_dual_service();
}
