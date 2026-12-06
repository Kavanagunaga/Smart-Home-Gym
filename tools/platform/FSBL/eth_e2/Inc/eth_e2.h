#ifndef ETH_E2_H
#define ETH_E2_H
#include "depth_protocol.h"
#include "eth_e1.h"
#if !defined(CONFIG_ETH_VIS_E2)
#error "E2 is an isolated one-frame build"
#endif
extern depth_snapshot_t g_e2_snapshot;
extern bool g_e2_sensor_stopped;
void vl53l9_e2_capture(void);
uint32_t eth_e2_center_bits(void);
_Noreturn void eth_e2_run(bool memory_ok);
#endif
