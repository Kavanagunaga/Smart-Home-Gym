#ifndef ETHERNETIF_E1_H
#define ETHERNETIF_E1_H
#include <stdbool.h>
#include "stm32n6xx_hal.h"
#include "lwip/netif.h"
extern ETH_HandleTypeDef g_e1_eth;
bool eth_e1_pins_ok(void);
err_t ethernetif_e1_init(struct netif *netif);
void ethernetif_e1_poll(struct netif *netif);
bool ethernetif_e1_link_poll(struct netif *netif);
bool ethernetif_e1_failed(void);
void ethernetif_e1_diagnostics(void);
#endif
