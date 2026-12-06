#ifndef ETH_E3_H
#define ETH_E3_H
#include <stdbool.h>
#include <stdint.h>

_Noreturn void eth_e3_run(bool memory_ok);
void vl53l9_e3_stream(void);
void eth_e3_network_init(void);
void eth_e3_service(void);
bool eth_e3_failed(void);
void eth_e3_capture_counter(uint32_t frame_id);
void eth_e3_offer(const float *values, uint32_t frame_id, uint64_t timestamp_us);
void eth_e3_transform_time(uint32_t cycles);
void eth_e3_dma_counters(uint32_t out[3]);
void eth_e3_sensor_error(void);

#endif
