#ifndef VL53L9_D1_H
#define VL53L9_D1_H

#include <stdbool.h>
#include <stdint.h>

#define D1_SENSOR_A 0U
#define D1_SENSOR_B 1U
#define D1_COUNT 2U
#define D1_MASK_A (1U << D1_SENSOR_A)
#define D1_MASK_B (1U << D1_SENSOR_B)
#define D1_MASK_BOTH (D1_MASK_A | D1_MASK_B)

typedef struct {
    uint32_t generation;
    uint32_t tick_ms;
} d1_irq_sample_t;

typedef enum {
    D1_START_HEALTH_FIRST,
    D1_START_IDENTITY_FIRST,
    D1_START_IDENTITY_NO_PREPROBES,
} d1_start_mode_t;

void d1_gpio_init(void);
int d1_set_xshut(uint8_t id, bool released);
int d1_legacy_address_absent(uint8_t id, uint8_t address);
int d1_set_sdr_timing(uint8_t id);

void d1_record_falling(uint16_t pin);
d1_irq_sample_t d1_sample_irq(uint8_t id);
int d1_bring_up(uint8_t selected, d1_start_mode_t mode);
void d1_app(void);

#endif
