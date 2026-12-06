/* Actual pinned lwIP core, fake link boundary. No sockets, NIC or MCU execution. */
#include "lwip/init.h"
#include "lwip/etharp.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t g_eth_lwip_heap[MEM_SIZE + 64U] __attribute__((aligned(32)));
static unsigned udp_packets;
static const uint8_t board_mac[6] = {2, 1, 2, 3, 4, 5};
static const uint8_t host_mac[6] = {2, 9, 8, 7, 6, 5};
u32_t sys_now(void) { return 0; }
_Noreturn void eth_e1_assert(const char *message) { fprintf(stderr, "%s\n", message); abort(); }

static uint32_t sum_words(const uint8_t *bytes, unsigned size) {
    uint32_t sum = 0;
    for (unsigned i = 0; i < size; i += 2) sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
    return sum;
}
static uint16_t folded(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xffffU) + (sum >> 16);
    return (uint16_t)sum;
}
static err_t capture(struct netif *netif, struct pbuf *p) {
    (void)netif;
    uint8_t frame[1536];
    assert(p->tot_len <= sizeof frame);
    assert(pbuf_copy_partial(p, frame, p->tot_len, 0) == p->tot_len);
    if (frame[12] == 8 && frame[13] == 0) {
        ++udp_packets;
        assert(p->tot_len == 60); /* Ethernet14 + IPv4 20 + UDP8 + exact18-byte payload. */
        assert(!memcmp(frame, host_mac, 6) && !memcmp(frame + 6, board_mac, 6));
        assert(frame[14] == 0x45 && frame[16] == 0 && frame[17] == 46 && frame[23] == 17);
        assert(!memcmp(frame + 26, "\xc0\xa8\x4d\x02\xc0\xa8\x4d\x01", 8));
        assert(frame[34] == 0xc3 && frame[35] == 0x51); /* src50001 */
        assert(frame[36] == 0xc3 && frame[37] == 0x50); /* dst50000 */
        assert(frame[38] == 0 && frame[39] == 26 && (frame[40] || frame[41]));
        assert(!memcmp(frame + 42, "VL53L9_ETH_TEST_V1", 18));
        assert(folded(sum_words(frame + 14, 20)) == 0xffffU);
        uint32_t pseudo = sum_words(frame + 26, 8) + 17U + 26U;
        assert(folded(pseudo + sum_words(frame + 34, 26)) == 0xffffU);
    }
    return ERR_OK;
}
static err_t init_interface(struct netif *netif) {
    memcpy(netif->hwaddr, board_mac, 6);
    netif->hwaddr_len = 6;
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    netif->output = etharp_output;
    netif->linkoutput = capture;
    return ERR_OK;
}
int main(void) {
    lwip_init();
    struct netif netif = {0};
    ip4_addr_t address, mask, gateway;
    assert(ip4addr_aton("192.168.77.2", &address));
    assert(ip4addr_aton("255.255.255.0", &mask));
    ip4_addr_set_zero(&gateway);
    assert(netif_add(&netif, &address, &mask, &gateway, NULL, init_interface, ethernet_input));
    netif_set_default(&netif);
    netif_set_link_up(&netif);
    netif_set_up(&netif);
    uint8_t arp[42] = {0};
    memcpy(arp, board_mac, 6); memcpy(arp + 6, host_mac, 6);
    memcpy(arp + 12, "\x08\x06\x00\x01\x08\x00\x06\x04\x00\x02", 10);
    memcpy(arp + 22, host_mac, 6); memcpy(arp + 28, "\xc0\xa8\x4d\x01", 4);
    memcpy(arp + 32, board_mac, 6); memcpy(arp + 38, "\xc0\xa8\x4d\x02", 4);
    struct pbuf *reply = pbuf_alloc(PBUF_RAW, sizeof arp, PBUF_RAM);
    assert(reply && pbuf_take(reply, arp, sizeof arp) == ERR_OK);
    assert(ethernet_input(reply, &netif) == ERR_OK);
    ip_addr_t host;
    assert(ipaddr_aton("192.168.77.1", &host));
    struct udp_pcb *pcb = udp_new();
    assert(pcb && udp_bind(pcb, IP_ADDR_ANY, 50001) == ERR_OK);
    struct pbuf *packet = pbuf_alloc(PBUF_TRANSPORT, 18, PBUF_RAM);
    assert(packet && pbuf_take(packet, "VL53L9_ETH_TEST_V1", 18) == ERR_OK);
    assert(udp_sendto(pcb, packet, &host, 50000) == ERR_OK);
    pbuf_free(packet);
    udp_remove(pcb);
    assert(udp_packets == 1);
    puts("PASS pinned lwIP ARP/IPv4/UDP exact payload, ports and software checksums");
    return 0;
}
