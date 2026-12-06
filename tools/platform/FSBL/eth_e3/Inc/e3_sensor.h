#ifndef E3_SENSOR_H
#define E3_SENSOR_H

#include <stdbool.h>
#include <stdint.h>
#include "vl53l9.h"

typedef struct {
    uint32_t cycles, tick_ms, generation, irq_cycles;
    uint8_t pin, pending;
} e3_pd9_sample_t;

typedef enum { E3_CMD_WRITE_BEGIN, E3_CMD_WRITE_END, E3_CMD_CLEARED } e3_command_point_t;

void e3_sensor_sample_pd9(e3_pd9_sample_t *sample);
int e3_sensor_configure(void *dev, uint32_t period_us, vl53l9_context_t context,
                        vl53l9_power_mode_t power, uint16_t exposure_ms);
int e3_sensor_prepare(void *dev);
void e3_sensor_command(bool ack, e3_command_point_t point);
void e3_sensor_wait_result(void *dev, int rc);
void e3_sensor_dma_done(void);
int e3_sensor_acknowledged(void *dev, int rc);
void e3_sensor_frame(uint32_t frame_id);
void e3_sensor_dump(void);

#endif
