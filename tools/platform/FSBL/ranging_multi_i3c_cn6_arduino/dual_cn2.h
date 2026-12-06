#ifndef DUAL_CN2_H
#define DUAL_CN2_H

#include <stdbool.h>

#include "stm32n6xx_hal.h"

void dual_cn2_set_timing(I3C_HandleTypeDef *bus, bool sdr);
void dual_cn2_boot(void);
void dual_daa_begin(const I3C_HandleTypeDef *bus, unsigned ccc);
void dual_daa_snapshot(const I3C_HandleTypeDef *bus);
void dual_daa_end(const I3C_HandleTypeDef *bus, HAL_StatusTypeDef status, uint64_t payload);
void dual_daa_report(void);

#ifdef CN2_POLL_FRAME_READY
int dual_cn2_poll_frame_ready(void *device);
#elif defined(CN2_DAA_ONLY_ENTDAA)
int dual_cn2_start_frame_dma(void *device, uint8_t *buffer, uint16_t size, unsigned *retries);
#endif

#endif
