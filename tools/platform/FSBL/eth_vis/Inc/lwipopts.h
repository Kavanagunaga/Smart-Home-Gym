#ifndef ETH_E1_LWIPOPTS_H
#define ETH_E1_LWIPOPTS_H
#include <stdint.h>
#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_ARP 1
#define LWIP_UDP 1
#define LWIP_ICMP 1
#define LWIP_TCP 0
#define LWIP_RAW 0
#define LWIP_DHCP 0
#define LWIP_AUTOIP 0
#define LWIP_DNS 0
#define LWIP_IGMP 0
#define LWIP_NETCONN 0
#define LWIP_SOCKET 0
#define LWIP_TIMERS 1
#define IP_REASSEMBLY 0
#define IP_FRAG 0
#define ARP_TABLE_SIZE 8
#define ARP_QUEUEING 0
#define MEM_ALIGNMENT 32
#define MEM_SIZE (32U * 1024U)
extern uint8_t g_eth_lwip_heap[MEM_SIZE + 64U];
#define LWIP_RAM_HEAP_POINTER g_eth_lwip_heap
#define MEM_LIBC_MALLOC 0
#define MEMP_MEM_MALLOC 0
#define MEMP_NUM_UDP_PCB 2
#define MEMP_NUM_SYS_TIMEOUT 8
#define PBUF_POOL_SIZE 8
#define PBUF_POOL_BUFSIZE 1536
#define LWIP_SUPPORT_CUSTOM_PBUF 1
#define LWIP_NETIF_HOSTNAME 1
#define LWIP_STATS 1
#define LWIP_STATS_DISPLAY 0
#define CHECKSUM_GEN_IP 1
#define CHECKSUM_GEN_UDP 1
#define CHECKSUM_CHECK_IP 1
#define CHECKSUM_CHECK_UDP 1
#define CHECKSUM_GEN_ICMP 1
#define CHECKSUM_CHECK_ICMP 1
#endif
