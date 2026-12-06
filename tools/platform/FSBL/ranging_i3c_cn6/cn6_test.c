#include "cn6_test.h"
#include "vl53l9_device_conf.h"

#include <inttypes.h>
#include <stdio.h>

#if !defined(CONFIG_HW_STEVAL_CAM) || defined(CONFIG_HW_X_NUCLEO_ARD) || NB_DEVICES != 1
#error "CN6 test requires the single factory camera descriptor"
#endif

/* Readable through SWD without consuming the user's VCP capture. */
volatile cn6_test_result_t cn6_result = {
    .initial_hal_rc = UINT32_MAX, .finish_hal_rc = UINT32_MAX,
};

int cn6_startup(void *device)
{
    const vl53l9_device_t *dev = device;
    I3C_HandleTypeDef *bus = dev ? dev->bus : NULL;
    I3C_TypeDef *instance = bus ? bus->Instance : NULL;
    unsigned number = instance == I3C2 ? 2U : instance == I3C1 ? 1U : 0U;
    uint32_t tim_hz = HAL_RCCEx_GetTIMGFreq();
    uint32_t psc = TIM2->PSC, arr = TIM2->ARR, ccr = TIM2->CCR1;
    uint32_t ap_clk_hz = tim_hz / (psc + 1U) / (arr + 1U);
    cn6_result.i3c_instance = (uintptr_t)instance;
    cn6_result.timg_hz = tim_hz;
    cn6_result.ap_clk_hz = ap_clk_hz;
    printf("[CN6 TEST] sensor=B device=0 controller=I3C%u instance=%p sda=PB11 scl=PB10 "
           "xshut=PO5 intr=PB13 ap_clk=PA0/TIM2_CH1 TIMG=%" PRIu32 " PSC=%" PRIu32
           " ARR=%" PRIu32 " CCR1=%" PRIu32 " AP_CLK_Hz=%" PRIu32 "\n",
           number, (void *)instance, tim_hz, psc, arr, ccr, ap_clk_hz);
    return instance == I3C2 && dev->xshut.port == XSHUT_CAM_GPIO_Port &&
           dev->xshut.pin == XSHUT_CAM_Pin && dev->address == VL53L9_DEFAULT_7BIT_ADDRESS &&
           ap_clk_hz == dev->ext_clock ? 0 : VL53L9_ERROR_INVALID_STATE;
}

void cn6_daa_phase(const I3C_HandleTypeDef *bus, uint32_t ccc, HAL_StatusTypeDef status)
{
    if (bus->Instance != I3C2) return;
    uint32_t i = cn6_result.phase_count;
    uint32_t error = bus->ErrorCode, evr = bus->Instance->EVR;
    if (i < sizeof cn6_result.phases / sizeof cn6_result.phases[0]) {
        cn6_result.phases[i] = (cn6_daa_phase_t){
            .ccc = ccc, .wait_rc = status, .error = error, .ser = bus->Instance->SER, .evr = evr,
        };
        cn6_result.phase_count = i + 1U;
    }
    if (!cn6_result.first_failed_ccc && (status != HAL_OK || error || (evr & I3C_EVR_ERRF)))
        cn6_result.first_failed_ccc = ccc;
}

void cn6_daa_report(int rc)
{
    cn6_result.daa_rc = rc;
    for (uint32_t i = 0; i < cn6_result.phase_count; ++i) {
        cn6_daa_phase_t p = cn6_result.phases[i];
        printf("[CN6 DAA] controller=I3C2 command=%s ccc=0x%02" PRIX32
               " wait_rc=%" PRIu32 " error=0x%08" PRIX32 " SER=0x%08" PRIX32
               " EVR=0x%08" PRIX32 "\n",
               p.ccc == 0x06U ? "RSTDAA" : "ENTDAA", p.ccc, p.wait_rc, p.error, p.ser, p.evr);
    }
    printf("[CN6 DAA RESULT] controller=I3C2 stage=%s rc=%d initial_hal_rc=%" PRIu32
           " finish_hal_rc=%" PRIu32 " first_failed_ccc=0x%02" PRIX32
           " TIMINGR0=0x%08" PRIX32 " TIMINGR1=0x%08" PRIX32 "\n",
           cn6_result.stage, rc, cn6_result.initial_hal_rc, cn6_result.finish_hal_rc,
           cn6_result.first_failed_ccc, cn6_result.timingr0, cn6_result.timingr1);
}
