#ifndef ETH_E1_IDENTITY_H
#define ETH_E1_IDENTITY_H
#include <stdbool.h>
#include <stdint.h>
bool eth_e1_make_mac(const uint32_t uid[3], uint8_t mac[6]);
#endif
