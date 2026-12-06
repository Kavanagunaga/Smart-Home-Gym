#ifndef ETH_E1_H
#define ETH_E1_H
#include <stdbool.h>
#include <stdint.h>
#if !defined(CONFIG_ETH_VIS_E1)
#error "This is the isolated E1 test target, not a continuous-streaming driver"
#endif
#define ETH_E1_DESC_BASE UINT32_C(0x34300000)
#define ETH_E1_DATA_BASE UINT32_C(0x34302000)
#define ETH_E1_MEMORY_END UINT32_C(0x34320000)
bool eth_e1_memory_configure(void);
void eth_e1_memory_initialize(void);
void eth_e1_memory_log(void);
bool eth_e1_security_configure(void);
void eth_e1_security_dump(void);
_Noreturn void eth_e1_assert(const char *message);
_Noreturn void eth_e1_run(bool memory_ok);
#endif
