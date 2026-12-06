#include "e3_sensor.h"

#include "eth_e3.h"
#include "main.h"
#include "vl53l9_interface.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"

#include <stdio.h>
#include <string.h>

/* Host margin after observable EOF retirement. ST does not specify a numeric
 * manual-trigger margin. Keep it independent from the sensor configuration. */
#define E3_RELEASE_GUARD_US 1000U
#define E3_RELEASE_TIMEOUT_MS 30U

enum {
    BEFORE_TRIGGER, TRIGGER_WRITE, TRIGGER_WRITTEN, TRIGGER_CLEARED,
    WAIT_RETURN, DMA_RETIRED, ACK_WRITE, ACK_WRITTEN, ACK_CLEARED, ACK_RETURN, RELEASED,
    POINTS
};

typedef struct {
    uint32_t begin_cycles, end_cycles, frame_counter;
    int rc;
    uint8_t error, fsm, command_error, ready;
    bool valid;
} sensor_status_t;

typedef struct {
    e3_pd9_sample_t points[POINTS];
    sensor_status_t before, timeout;
    uint32_t attempt, frame_id, seen;
    uint32_t after_ack_error_cycles;
    int wait_rc, ack_rc, release_rc, error_rc, after_ack_error_rc;
    uint8_t error_before, error_after_ack, ready_after_ack;
    uint8_t ack_command_error;
    bool parsed, after_ack_status_seen;
} trace_t;

static trace_t traces[2];
static uint32_t attempt, period_cycles, guard_cycles, pace_timeout_ms;
static uint32_t last_trigger_clear, release_cycles;
static bool triggered, released;

static trace_t *current(void) {
    return &traces[attempt % 2U];
}

static void mark(unsigned point) {
    trace_t *trace = current();
    e3_sensor_sample_pd9(&trace->points[point]);
    trace->seen |= 1U << point;
}

static void status_probe(void *dev, sensor_status_t *status) {
    status->begin_cycles = platform_profiler_get_timestamp();
    int rc = vl53l9_read8(dev, VL53L9_REGADDR_ERROR_STATUS, &status->error);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_SYSTEM_FSM, &status->fsm);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_COMMAND_ERROR, &status->command_error);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_FRAME_READY, &status->ready);
    if (!rc) rc = vl53l9_read32(dev, VL53L9_REGADDR_FRAME_COUNTER, &status->frame_counter);
    status->end_cycles = platform_profiler_get_timestamp();
    status->rc = rc;
    status->valid = true;
}

int e3_sensor_configure(void *dev, uint32_t expected_period_us, vl53l9_context_t expected_context,
                        vl53l9_power_mode_t expected_power, uint16_t expected_exposure_ms) {
    vl53l9_sync_mode_t sync;
    vl53l9_context_t context;
    vl53l9_power_mode_t power;
    uint32_t period_us;
    uint16_t exposure_ms;
    int rc = vl53l9_get_sync_mode(dev, &sync);
    if (!rc) rc = vl53l9_get_frame_period(dev, &period_us);
    if (!rc) rc = vl53l9_get_context(dev, &context);
    if (!rc) rc = vl53l9_get_power_mode(dev, &power);
    if (!rc) rc = vl53l9_get_exposure(dev, context, &exposure_ms);
    if (rc) return rc;
    printf("[E3 SENSOR CONFIG] sync=%u period_us=%lu context=%u power=%u exposure_readback_ms=%u "
           "exposure_requested_ms=%u release_guard_us=%u core_hz=%lu\n",
           (unsigned)sync, (unsigned long)period_us, (unsigned)context, (unsigned)power,
           (unsigned)exposure_ms, (unsigned)expected_exposure_ms, E3_RELEASE_GUARD_US,
           (unsigned long)SystemCoreClock);
    if (sync != VL53L9_SYNC_MANUAL || context != expected_context || power != expected_power ||
        period_us != expected_period_us || period_us < 10000U || period_us > 1000000U ||
        /* The installed getter rounds the reconstructed exposure up to whole ms. */
        exposure_ms < expected_exposure_ms || exposure_ms > (unsigned)expected_exposure_ms + 1U ||
        SystemCoreClock < 1000000U) return VL53L9_ERROR_INVALID_STATE;

    period_cycles = (uint32_t)(((uint64_t)SystemCoreClock * period_us + 999999U) / 1000000U);
    guard_cycles = (uint32_t)(((uint64_t)SystemCoreClock * E3_RELEASE_GUARD_US + 999999U) / 1000000U);
    pace_timeout_ms = (period_us + 999U) / 1000U + 10U;
    return 0;
}

static int wait_trigger_deadline(void) {
    if (!triggered) return 0;
    if (!released) return VL53L9_ERROR_INVALID_STATE;
    uint32_t started = HAL_GetTick();
    for (;;) {
        if (eth_e3_failed()) return VL53L9_ERROR_INVALID_STATE;
        uint32_t now = platform_profiler_get_timestamp();
        if ((uint32_t)(now - last_trigger_clear) >= period_cycles &&
            (uint32_t)(now - release_cycles) >= guard_cycles) return 0;
        if ((uint32_t)(HAL_GetTick() - started) >= pace_timeout_ms) return VL53L9_ERROR_TIMEOUT;
        eth_e3_service();
    }
}

int e3_sensor_prepare(void *dev) {
    ++attempt;
    trace_t *trace = current();
    memset(trace, 0, sizeof *trace);
    trace->attempt = attempt;
    int rc = wait_trigger_deadline();
    if (rc) return rc;

    /* These reads take place before PD9 is armed, with the previous DMA retired. */
    if (attempt <= 2U) {
        status_probe(dev, &trace->before);
        trace->error_rc = trace->before.rc;
        trace->error_before = trace->before.error;
        if (trace->error_rc) return trace->error_rc;
        if (trace->before.fsm != 3U || trace->before.command_error ||
            (trace->before.ready & VL53L9_REGFIELD_FRAME_READY)) return VL53L9_ERROR_INVALID_STATE;
    } else {
        trace->error_rc = vl53l9_read8(dev, VL53L9_REGADDR_ERROR_STATUS, &trace->error_before);
        if (trace->error_rc) return trace->error_rc;
    }
    mark(BEFORE_TRIGGER);
    return trace->error_before ? VL53L9_ERROR_INVALID_STATE : 0;
}

void e3_sensor_command(bool ack, e3_command_point_t point) {
    if (!attempt) return;
    unsigned stage = (ack ? ACK_WRITE : TRIGGER_WRITE) + (unsigned)point;
    mark(stage);
    if (!ack && point == E3_CMD_CLEARED) {
        last_trigger_clear = current()->points[stage].cycles;
        triggered = true;
        released = false;
    }
}

void e3_sensor_wait_result(void *dev, int rc) {
    mark(WAIT_RETURN);
    current()->wait_rc = rc;
    /* GPIO timeout owns no raw DMA buffer. Read registers for attribution only. */
    if (rc) status_probe(dev, &current()->timeout);
}

void e3_sensor_dma_done(void) {
    mark(DMA_RETIRED);
}

int e3_sensor_acknowledged(void *dev, int rc) {
    trace_t *trace = current();
    trace->ack_rc = rc;
    mark(ACK_RETURN);
    if (rc) return rc;
    uint32_t started = HAL_GetTick();
    uint32_t poll_ms = started;
    bool first = true;
    for (;;) {
        uint32_t now = HAL_GetTick();
        if (first || now != poll_ms) {
            first = false;
            poll_ms = now;
            trace->release_rc = vl53l9_read8(dev, VL53L9_REGADDR_FRAME_READY, &trace->ready_after_ack);
            if (trace->release_rc) return trace->release_rc;
            e3_pd9_sample_t sample;
            e3_sensor_sample_pd9(&sample);
            if (!(trace->ready_after_ack & VL53L9_REGFIELD_FRAME_READY) && sample.pin && !sample.pending) {
                trace->points[RELEASED] = sample;
                trace->seen |= 1U << RELEASED;
                release_cycles = sample.cycles;
                released = true;
                break;
            }
        }
        if ((uint32_t)(now - started) >= E3_RELEASE_TIMEOUT_MS) {
            trace->release_rc = VL53L9_ERROR_TIMEOUT;
            return trace->release_rc;
        }
        eth_e3_service();
    }

    trace->release_rc = vl53l9_read8(dev, VL53L9_REGADDR_COMMAND_ERROR, &trace->ack_command_error);
    if (trace->release_rc) return trace->release_rc;
    if (trace->ack_command_error) return VL53L9_ERROR_INVALID_STATE;

    /* Bracket the first two commands' error status without writing/clearing it. */
    if (attempt <= 2U) {
        trace->after_ack_status_seen = true;
        trace->after_ack_error_rc = vl53l9_read8(dev, VL53L9_REGADDR_ERROR_STATUS, &trace->error_after_ack);
        trace->after_ack_error_cycles = platform_profiler_get_timestamp();
        if (trace->after_ack_error_rc) return trace->after_ack_error_rc;
        if (trace->error_after_ack) return VL53L9_ERROR_INVALID_STATE;
    }
    return 0;
}

static void print_status(const char *label, const sensor_status_t *s) {
    if (!s->valid) return;
    printf("[E3 TOF] %s cyc=%lu..%lu rc=%d error=%02X fsm=%u cmd_error=%u ready=%02X counter=%lu\n",
           label, (unsigned long)s->begin_cycles, (unsigned long)s->end_cycles, s->rc,
           (unsigned)s->error, (unsigned)s->fsm, (unsigned)s->command_error,
           (unsigned)s->ready, (unsigned long)s->frame_counter);
}

static void dump_trace(const trace_t *trace) {
    static const char *const labels[] = {
        "pre_trigger", "trigger_write", "trigger_written", "trigger_cleared", "wait_return",
        "dma_retired", "ack_write", "ack_written", "ack_cleared", "ack_return", "release_confirmed"
    };
    printf("[E3 TOF] attempt=%lu parsed=%u frame=%lu wait_rc=%d ack_rc=%d release_rc=%d "
           "pre_error_rc=%d pre_error=%02X post_ack_seen=%u post_ack_rc=%d post_ack_error=%02X "
           "ready_after_ack=%02X ack_cmd_error=%02X\n",
           (unsigned long)trace->attempt, (unsigned)trace->parsed, (unsigned long)trace->frame_id,
           trace->wait_rc, trace->ack_rc, trace->release_rc, trace->error_rc, (unsigned)trace->error_before,
           (unsigned)trace->after_ack_status_seen, trace->after_ack_error_rc,
           (unsigned)trace->error_after_ack, (unsigned)trace->ready_after_ack,
           (unsigned)trace->ack_command_error);
    print_status("pre_status", &trace->before);
    for (unsigned i = 0; i < POINTS; ++i) {
        if (!(trace->seen & (1U << i))) continue;
        const e3_pd9_sample_t *s = &trace->points[i];
        printf("[E3 TOF] %s ms=%lu cyc=%lu irq=%lu irq_cyc=%lu pin=%u pending=%u\n", labels[i],
               (unsigned long)s->tick_ms, (unsigned long)s->cycles,
               (unsigned long)s->generation, (unsigned long)s->irq_cycles,
               (unsigned)s->pin, (unsigned)s->pending);
        if (i == WAIT_RETURN) print_status("timeout_status", &trace->timeout);
    }
    if (trace->after_ack_status_seen) {
        printf("[E3 TOF] post_ack_status cyc=%lu rc=%d error=%02X\n",
               (unsigned long)trace->after_ack_error_cycles, trace->after_ack_error_rc,
               (unsigned)trace->error_after_ack);
    }
}

void e3_sensor_dump(void) {
    if (attempt > 1U) dump_trace(&traces[(attempt - 1U) % 2U]);
    if (attempt) dump_trace(current());
}

void e3_sensor_frame(uint32_t frame_id) {
    current()->frame_id = frame_id;
    current()->parsed = true;
    if (attempt == 2U) e3_sensor_dump(); /* Startup only, via E3's deferred console when RX is active. */
}
