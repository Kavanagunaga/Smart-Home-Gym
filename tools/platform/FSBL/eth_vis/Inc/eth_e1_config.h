#ifndef ETH_E1_CONFIG_H
#define ETH_E1_CONFIG_H
/* Development addresses: check conflicts before applying the documented host setup. */
#define ETH_E1_BOARD_IPV4 "192.168.77.2"
#define ETH_E1_HOST_IPV4 "192.168.77.1"
#define ETH_E1_NETMASK "255.255.255.0"
#define ETH_E1_DEST_PORT 50000U
#define ETH_E1_SOURCE_PORT 50001U
#define ETH_E1_TEST_PAYLOAD "VL53L9_ETH_TEST_V1"
#define ETH_E1_ACK_PAYLOAD "VL53L9_ETH_ACK_V1"
#define ETH_E1_SEND_INTERVAL_MS 1000U
#define ETH_E1_LINK_INTERVAL_MS 250U
/* E1 ONLY: bounded waiting is intentional while ToF is held in reset. */
#define ETH_E1_TX_TIMEOUT_MS 20U
#define ETH_E1_PACKET_BYTES 1536U
#define ETH_E1_RX_SLOTS 12U
#endif
