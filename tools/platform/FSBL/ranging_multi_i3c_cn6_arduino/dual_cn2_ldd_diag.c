#include "dual_cn2_ldd_diag.h"

#include "dual_ranging.h"
#include "main.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"

#include <inttypes.h>
#include <stdio.h>

#define CABDT_ERROR_LDD_FAULT 0x0F00U

typedef struct {
    const char *phase;
    uint32_t tick_ms;
    uint32_t frame_counter;
    int operation_rc;
    int read_rc;
    uint16_t error_code;
    uint8_t id;
    uint8_t error_status;
    uint8_t fsm;
    uint8_t command_error;
    uint8_t frame_ready;
    uint8_t command;
    vl53l9_sync_mode_t sync_mode;
} ldd_snapshot_t;

static ldd_snapshot_t snapshots[32];
static unsigned snapshot_count;
static bool verified[NB_DEVICES];
static uint32_t verified_frame[NB_DEVICES];

void dual_ldd_report(void)
{
    for (unsigned i = 0; i < snapshot_count; ++i) {
        const ldd_snapshot_t *s = &snapshots[i];
        printf("[LDD TRACE] id=%u phase=%s t_ms=%" PRIu32 " rc=%d ERROR_CODE=0x%04X ERROR_STATUS=0x%02X",
               (unsigned)s->id, s->phase, s->tick_ms, s->operation_rc,
               (unsigned)s->error_code, (unsigned)s->error_status);
        if (s->read_rc == 0) {
            printf(" SYSTEM_FSM=0x%02X FRAME_READY=%u ready_raw=0x%02X COMMAND=0x%02X COMMAND_ERROR=0x%02X"
                   " frame=%" PRIu32 " SYNCHRO=0x%02X\n",
                   (unsigned)s->fsm, (unsigned)(s->frame_ready & VL53L9_REGFIELD_FRAME_READY),
                   (unsigned)s->frame_ready, (unsigned)s->command,
                   (unsigned)s->command_error, s->frame_counter, (unsigned)s->sync_mode);
        } else {
            printf(" snapshot_rc=%d\n", s->read_rc);
        }
    }
    snapshot_count = 0U;
}

static int read_snapshot(vl53l9_device_t *dev, ldd_snapshot_t *s)
{
    uint8_t fw_status[3];
    int rc = vl53l9_read(dev, VL53L9_REGADDR_SYSTEM_FSM, fw_status, sizeof fw_status);
    if (rc != 0) return rc;
    s->fsm = fw_status[0];
    s->command_error = fw_status[1];
    s->frame_ready = fw_status[2];

    rc = vl53l9_read8(dev, VL53L9_REGADDR_COMMAND, &s->command);
    if (rc != 0) return rc;
    rc = vl53l9_read32(dev, VL53L9_REGADDR_FRAME_COUNTER, &s->frame_counter);
    if (rc != 0) return rc;
    return vl53l9_get_sync_mode(dev, &s->sync_mode);
}

static void halt_on_fault(vl53l9_device_t *dev, const ldd_snapshot_t *s)
{
    uint8_t bytes[5] = {0};
    int reads[5];
    for (uint16_t i = 0; i < 5U; ++i) {
        reads[i] = vl53l9_read8(dev, VL53L9_REGADDR_LDD_STATUS(i), &bytes[i]);
    }

    const char *fault = s->error_code == CABDT_ERROR_LDD_FAULT ?
                        "CABDT_ERROR_LDD_FAULT" : "sensor_error";
    printf("[LDD FAULT] id=%u phase=%s ERROR_CODE=0x%04X ERROR_STATUS=0x%02X name=%s\n",
           (unsigned)s->id, s->phase, (unsigned)s->error_code, (unsigned)s->error_status, fault);
    for (uint16_t i = 0; i < 5U; ++i) {
        unsigned addr = VL53L9_REGADDR_LDD_STATUS(i);
        if (reads[i] == 0) {
            printf("[LDD REG] id=%u reg=0x%04X value=0x%02X\n",
                   (unsigned)s->id, addr, (unsigned)bytes[i]);
        } else {
            printf("[LDD REG] id=%u reg=0x%04X read_rc=%d\n", (unsigned)s->id, addr, reads[i]);
        }
    }
    dual_ldd_report();
    puts("[LDD HALT] Acquisition stopped. Sensor fault state preserved.");
    /* Leave XSHUT and the command register alone to preserve the latched status. */
    for (;;) __WFI();
}

static void sample(uint8_t id, const char *phase, int operation_rc, bool trace)
{
    vl53l9_device_t *dev = vl53l9_get_device(id);
    ldd_snapshot_t s = {.id = id, .phase = phase, .tick_ms = HAL_GetTick(), .operation_rc = operation_rc};
    uint8_t error[3];
    int rc = vl53l9_read(dev, VL53L9_REGADDR_ERROR_CODE, error, sizeof error);
    if (rc != 0) {
        printf("[LDD TRACE] id=%u phase=%s rc=%d fault_read_rc=%d\n",
               (unsigned)id, phase, operation_rc, rc);
        dual_require(id, "ldd_fault_read", rc);
        return;
    }
    s.error_code = (uint16_t)(error[0] | ((uint16_t)error[1] << 8));
    s.error_status = error[2];
    bool fault = s.error_code != 0U || s.error_status != 0U;
    if (!trace && !fault && operation_rc == 0) return;

    s.read_rc = read_snapshot(dev, &s);
    if (snapshot_count == sizeof snapshots / sizeof snapshots[0]) dual_ldd_report();
    snapshots[snapshot_count++] = s;
    if (fault) halt_on_fault(dev, &s);
    dual_require(id, "ldd_snapshot", s.read_rc);
}

void dual_ldd_boundary(uint8_t id, const char *phase, int operation_rc)
{
    sample(id, phase, operation_rc, !verified[id]);
}

void dual_ldd_check(uint8_t id, const char *phase)
{
    sample(id, phase, 0, false);
}

void dual_ldd_verified(uint8_t id, uint32_t frame)
{
    if (verified[id]) return;
    verified_frame[id] = frame;
    verified[id] = true;
    if (verified[DUAL_CAMERA] && verified[DUAL_ARDUINO]) {
        dual_ldd_report();
        printf("[LDD FRAMES VERIFIED] B=%" PRIu32 " A=%" PRIu32 "\n",
               verified_frame[DUAL_CAMERA], verified_frame[DUAL_ARDUINO]);
    }
}

void dual_ldd_profile(uint8_t id)
{
    vl53l9_device_t *dev = vl53l9_get_device(id);
    vl53l9_context_t context;
    vl53l9_power_mode_t power;
    vl53l9_dss_mode_t dss;
    vl53l9_sync_mode_t sync;
    uint32_t period;
    uint16_t exposure;
    uint8_t binning, lut, output;

    dual_require(id, "read_context", vl53l9_get_context(dev, &context));
    dual_require(id, "read_power", vl53l9_get_power_mode(dev, &power));
    dual_require(id, "read_sync", vl53l9_get_sync_mode(dev, &sync));
    dual_require(id, "read_period", vl53l9_get_frame_period(dev, &period));
    dual_require(id, "read_binning", vl53l9_get_binning(dev, context, &binning));
    dual_require(id, "read_exposure", vl53l9_get_exposure(dev, context, &exposure));
    dual_require(id, "read_dss", vl53l9_get_dss(dev, context, &dss));
    dual_require(id, "read_dss_lut", vl53l9_get_dss_default_index(dev, &lut));
    dual_require(id, "read_output", vl53l9_read8(dev, VL53L9_REGADDR_OUTPUT_IF, &output));
    printf("[LDD PROFILE] id=%u context=%u power=%u sync=%u period_us=%" PRIu32
           " binning=%u exposure_ms=%u dss=%u lut=%u output=%u\n",
           (unsigned)id, (unsigned)context, (unsigned)power, (unsigned)sync, period,
           (unsigned)binning, (unsigned)exposure, (unsigned)dss, (unsigned)lut,
           (unsigned)(output & VL53L9_REGFIELD_OUTPUT_IF));
}
