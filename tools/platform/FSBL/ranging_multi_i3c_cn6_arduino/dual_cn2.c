#include "dual_cn2.h"

#ifdef CN2_LDD_DIAG
#include "dual_cn2_ldd_diag.h"
#include "dual_ranging.h"
#endif

#include <inttypes.h>
#include <stdio.h>

#ifdef CN2_DAA_ONLY_ENTDAA
#include "vl53l9.h"
#endif

#ifdef CN2_FAST_TIMING
#define CN2_PROFILE_NAME "fast"
#define CN2_SDR_OD_LOW 0x47U
#define CN2_SDR_PP_COUNT 0x0BU
#else
#define CN2_PROFILE_NAME "safe"
#define CN2_SDR_OD_LOW 0x63U
#define CN2_SDR_PP_COUNT 0x13U
#endif

/* One target per bus: RSTDAA, ENTDAA responder, ENTDAA completion. */
typedef struct {
    unsigned bus;
    unsigned ccc;
    HAL_StatusTypeDef status;
    HAL_I3C_StateTypeDef state;
    uint32_t error;
    uint32_t ser;
    uint32_t evr;
    uint64_t pid;
    bool captured;
} daa_phase_t;

static daa_phase_t phases[3];
static unsigned phase_count;
static const I3C_HandleTypeDef *active_bus;

void dual_cn2_set_timing(I3C_HandleTypeDef *bus, bool sdr)
{
    /* At 200 MHz, 0x63 encodes 500 ns and matches the CN6 DAA timing. */
    const uint8_t daa_count = 0x63U;
    LL_I3C_CtrlBusConfTypeDef *timing = &bus->Init.CtrlBusCharacteristic;
    timing->SCLI2CHighDuration = sdr ? 0x00U : daa_count;
    timing->SCLODLowDuration = sdr ? CN2_SDR_OD_LOW : daa_count;
    timing->SCLI3CHighDuration = sdr ? CN2_SDR_PP_COUNT : daa_count;
    timing->SCLPPLowDuration = timing->SCLI3CHighDuration;
    timing->BusFreeDuration = 0x33U;
}

void dual_cn2_boot(void)
{
    /* SystemInit gates SYSCFG after programming the compensation cells. */
    const bool syscfg_clock_enabled = __HAL_RCC_SYSCFG_IS_CLK_ENABLED();
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    const uint32_t vdd_cccr = SYSCFG->VDDCCCR;
    const uint32_t vddio4_cccr = SYSCFG->VDDIO4CCCR;
    if (!syscfg_clock_enabled) {
        __HAL_RCC_SYSCFG_CLK_DISABLE();
    }

    printf("[DUAL CONFIG] I3C2_ROUTE=cn2 CN2_TIMING_PROFILE=" CN2_PROFILE_NAME
#ifdef CN2_DAA_MODE_NAME
           " CN2_DAA_MODE=" CN2_DAA_MODE_NAME
#endif
#ifdef CN2_POLL_FRAME_READY
           " CN2_POLL_FRAME_READY=1"
#endif
#ifdef CN2_LDD_DIAG
           " CN2_LDD_DIAG=1"
#endif
           " TIMINGR0=0x%08" PRIX32 " TIMINGR1=0x%08" PRIX32
           " VDDCCCR=0x%08" PRIX32 " VDDIO4CCCR=0x%08" PRIX32 "\n",
           I3C2->TIMINGR0, I3C2->TIMINGR1, vdd_cccr, vddio4_cccr);
}

void dual_daa_begin(const I3C_HandleTypeDef *bus, unsigned ccc)
{
    if (phase_count >= sizeof phases / sizeof phases[0]) return;
    active_bus = bus;
    phases[phase_count] = (daa_phase_t){.bus = bus->Instance == I3C1 ? 1U : 2U, .ccc = ccc};
}

void dual_daa_snapshot(const I3C_HandleTypeDef *bus)
{
    if (bus != active_bus) return;
    daa_phase_t *phase = &phases[phase_count];
    if (!phase->captured) {
        phase->evr = bus->Instance->EVR;
        phase->ser = bus->Instance->SER;
        phase->captured = true;
    }
}

void dual_daa_end(const I3C_HandleTypeDef *bus, HAL_StatusTypeDef status, uint64_t payload)
{
    if (bus != active_bus) return;
    daa_phase_t *phase = &phases[phase_count++];
    phase->status = status;
    phase->state = bus->State;
    phase->error = bus->ErrorCode;
    phase->pid = __builtin_bswap64(payload) >> 16;
    active_bus = NULL;
}

void dual_daa_report(void)
{
    for (unsigned i = 0; i < phase_count; ++i) {
        const daa_phase_t *phase = &phases[i];
        printf("[DUAL CCC] bus=I3C%u phase=%s ccc=0x%02X hal=%d state=0x%02X ErrorCode=0x%08" PRIX32
               " pre_clear_SER=0x%08" PRIX32 " pre_clear_EVR=0x%08" PRIX32 " PID=0x%04" PRIX32 "%08" PRIX32 "\n",
               phase->bus, phase->ccc == 0x06U ? "RSTDAA" : "ENTDAA",
               phase->ccc, (int)phase->status, (unsigned)phase->state, phase->error,
               phase->ser, phase->evr, (uint32_t)(phase->pid >> 32), (uint32_t)phase->pid);
    }
    phase_count = 0;
}

#ifdef CN2_POLL_FRAME_READY
int dual_cn2_poll_frame_ready(void *device)
{
    const uint32_t timeout_ms = 300U;
    const uint32_t delay_ms = 5U;
    const uint32_t started = HAL_GetTick();
    unsigned attempts = 0U;
    uint8_t last_raw = 0U;
    uint8_t raw_or = 0U;

    do {
#ifdef CN2_LDD_DIAG
        dual_ldd_check(DUAL_CAMERA, "poll_ready");
#endif
        uint8_t ready = 0U;
        ++attempts;
        int rc = vl53l9_poll_frame_raw(device, &ready, &last_raw);
        if (rc != 0) {
            return rc;
        }
        raw_or |= last_raw;
        if (ready == 1U) {
            return 0;
        }
        if (HAL_GetTick() - started >= timeout_ms - delay_ms) {
            break;
        }
        HAL_Delay(delay_ms);
    } while (HAL_GetTick() - started < timeout_ms);

    printf("[DUAL FRAME POLL TIMEOUT] id=0 attempts=%u last_raw=0x%02X raw_or=0x%02X\n",
           attempts, (unsigned)last_raw, (unsigned)raw_or);
#ifndef CN2_LDD_DIAG
    if (raw_or == 0U) {
        vl53l9_status_t status = {0};
        vl53l9_sync_mode_t sync_mode;
        int status_rc = vl53l9_get_status(device, &status);
        int sync_rc = vl53l9_get_sync_mode(device, &sync_mode);

        if (status_rc == 0) {
            /* The driver reads ERROR_STATUS into the first byte of the bitfield struct. */
            const uint8_t error_status = *(const uint8_t *)&status.error;
            printf("[DUAL FRAME POLL STATUS] id=0 SYSTEM_FSM=0x%02X COMMAND_ERROR=0x%02X"
                   " ERROR_CODE=0x%04X ERROR_STATUS=0x%02X\n",
                   (unsigned)status.fsm, (unsigned)status.command,
                   (unsigned)status.firmware, (unsigned)error_status);
        } else {
            printf("[DUAL FRAME POLL STATUS] id=0 status_rc=%d\n", status_rc);
        }
        if (sync_rc == 0) {
            printf("[DUAL FRAME POLL SYNC] id=0 SYNCHRO=0x%02X\n", (unsigned)sync_mode);
        } else {
            printf("[DUAL FRAME POLL SYNC] id=0 sync_rc=%d\n", sync_rc);
        }
    }
#endif
    return VL53L9_ERROR_TIMEOUT;
}
#elif defined(CN2_DAA_ONLY_ENTDAA)
int dual_cn2_start_frame_dma(void *device, uint8_t *buffer, uint16_t size, unsigned *retries)
{
    const uint32_t timeout_ms = 200U;
    const uint32_t delay_ms = 5U;

    *retries = 0U;
    int rc = vl53l9_get_frame_async(device, buffer, size);
    if (rc != VL53L9_ERROR_INVALID_STATE) {
        return rc;
    }

    const uint32_t started = HAL_GetTick();
    while (HAL_GetTick() - started < timeout_ms - delay_ms) {
        HAL_Delay(delay_ms);
        if (HAL_GetTick() - started >= timeout_ms) {
            break;
        }

        ++*retries;
        uint8_t ready = 0U;
        rc = vl53l9_poll_frame(device, &ready);
        if (rc != 0) {
            return rc;
        }
        if (ready == 0U) {
            continue;
        }
        if (HAL_GetTick() - started >= timeout_ms) {
            break;
        }

        rc = vl53l9_get_frame_async(device, buffer, size);
        if (rc != VL53L9_ERROR_INVALID_STATE) {
            return rc;
        }
    }
    return VL53L9_ERROR_TIMEOUT;
}
#endif
