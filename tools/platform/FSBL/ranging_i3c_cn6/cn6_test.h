#ifndef CN6_TEST_H
#define CN6_TEST_H

#include "main.h"
#include <stdint.h>

typedef struct {
    uint32_t ccc, wait_rc, error, ser, evr;
} cn6_daa_phase_t;

typedef struct {
    uint32_t i3c_instance, timg_hz, ap_clk_hz, timingr0, timingr1;
    uint32_t initial_hal_rc, finish_hal_rc, phase_count, first_failed_ccc;
    int32_t daa_rc;
    const char *stage;
    cn6_daa_phase_t phases[3];
    uint32_t processed_count, processed_frame;
} cn6_test_result_t;

extern volatile cn6_test_result_t cn6_result;

int cn6_startup(void *dev);
void cn6_daa_phase(const I3C_HandleTypeDef *bus, uint32_t ccc, HAL_StatusTypeDef status);
void cn6_daa_report(int rc);

#endif
