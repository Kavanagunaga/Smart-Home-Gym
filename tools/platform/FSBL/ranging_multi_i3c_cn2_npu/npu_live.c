#include "npu_live.h"

#include "eth_e1.h"
#include "live_preprocess.h"
#include "live_reps.h"
#include "network_contract.h"
#include "npu_memory.h"
#include "stai_network.h"
#include "stm32n6xx_hal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { CLASSES = 16, SMOOTH_WINDOWS = 3, TIMEOUT_MS = 400 };
extern uint8_t __weights_start[], __weights_end[], __weights_load[], __activation_start[];

_Static_assert(STAI_NETWORK_IN_1_SIZE_BYTES == LIVE_INPUT_BYTES, "Wrong input size");
_Static_assert(STAI_NETWORK_OUT_1_SIZE_BYTES == CLASSES, "Wrong output size");
_Static_assert(STAI_NETWORK_IN_1_FORMAT == STAI_FORMAT_S8 && STAI_NETWORK_OUT_1_FORMAT == STAI_FORMAT_S8,
               "Expected signed INT8 tensors");

static uint16_t history[LIVE_FRAMES][LIVE_PIXELS] __attribute__((section(".live_history"), aligned(64)));
static live_preprocess_t preprocess;
static live_reps_t reps;
STAI_ALIGNED(STAI_NETWORK_CONTEXT_ALIGNMENT)
static stai_network context[STAI_NETWORK_CONTEXT_SIZE];

static int8_t *input;
static const int8_t *output;
static bool enabled, scheduled, running;
static uint32_t start_tick, start_cycles, win_id, dropped_windows, max_step_cycles;
static uint32_t encode_start, encode_cycles, scheduled_pair;
static unsigned encoded_frames;
static float scores[SMOOTH_WINDOWS][CLASSES];
static unsigned score_slot, score_count;
static const float output_scale[] = STAI_NETWORK_OUT_1_SCALES;
static const int output_offset[] = STAI_NETWORK_OUT_1_OFFSETS;

static void hardware_fail(const char *stage, unsigned long code)
{
    printf("[NPU ERROR] stage=%s code=0x%08lx\r\n", stage, code);
    eth_e1_assert("NPU SRAM or RIF configuration");
}

static void runtime_fail(const char *stage, stai_return_code code)
{
    enabled = false;
    printf("[NPU ERROR] stage=%s code=0x%08lx\r\n", stage, (unsigned long)code);
    eth_e1_security_dump();
}

static void count_pair(void *arg, const live_preprocess_t *state, uint64_t stamp_us)
{
    (void)arg;
    live_reps_frame(&reps, state, stamp_us);
}

void npu_live_init(void)
{
    npu_configure_memory(true, hardware_fail);
    live_heap_report();
    size_t bytes = (uintptr_t)__weights_end - (uintptr_t)__weights_start;
    memcpy(__weights_start, __weights_load, bytes);
    SCB_CleanDCache_by_Addr(__weights_start, (int32_t)bytes);

    stai_return_code rc = stai_runtime_init();
    if (rc == STAI_SUCCESS)
        rc = stai_network_init(context);
    stai_ptr inputs[STAI_NETWORK_IN_NUM], outputs[STAI_NETWORK_OUT_NUM];
    stai_size in_count = STAI_NETWORK_IN_NUM, out_count = STAI_NETWORK_OUT_NUM;
    if (rc == STAI_SUCCESS)
        rc = stai_network_get_inputs(context, inputs, &in_count);
    if (rc == STAI_SUCCESS)
        rc = stai_network_get_outputs(context, outputs, &out_count);
    if (rc != STAI_SUCCESS || in_count != 1 || out_count != 1 ||
        inputs[0] != __activation_start || outputs[0] != __activation_start) {
        runtime_fail("init_or_io", rc);
        return;
    }
    input = (int8_t *)inputs[0];
    output = (const int8_t *)outputs[0];
    preprocess.history = history;
    preprocess.on_pair = count_pair;
    live_reps_reset(&reps);
    enabled = true;
    puts("[NPU READY] input=0x34200000 frames=32 stride=8\r");
}

static void queue_window(void *arg, const live_preprocess_t *state)
{
    (void)arg;
    if (scheduled || running) {
        ++dropped_windows;
        return;
    }
    win_id = (state->paired - LIVE_FRAMES) / LIVE_STRIDE + 1;
    scheduled_pair = state->paired;
    encode_start = DWT->CYCCNT;
    encoded_frames = 0;
    scheduled = true;
}

void npu_live_frame(unsigned sensor, const float *depth, uint64_t stamp_us)
{
    if (enabled)
        live_push_depth(&preprocess, sensor, stamp_us, depth, queue_window, NULL);
}

static unsigned smooth_output(float *confidence)
{
    int8_t peak = output[0];
    for (unsigned i = 1; i < CLASSES; ++i)
        if (output[i] > peak)
            peak = output[i];

    const float max_logit = ((int)peak - output_offset[0]) * output_scale[0];
    float *row = scores[score_slot];
    float total = 0.0f;
    for (unsigned i = 0; i < CLASSES; ++i) {
        float logit = ((int)output[i] - output_offset[0]) * output_scale[0];
        row[i] = expf(logit - max_logit);
        total += row[i];
    }
    for (unsigned i = 0; i < CLASSES; ++i)
        row[i] /= total;
    score_slot = (score_slot + 1) % SMOOTH_WINDOWS;
    if (score_count < SMOOTH_WINDOWS)
        ++score_count;

    unsigned best = 0;
    float highest = 0.0f;
    for (unsigned i = 0; i < CLASSES; ++i) {
        float avg = 0.0f;
        for (unsigned j = 0; j < score_count; ++j)
            avg += scores[j][i];
        if (avg > highest) {
            best = i;
            highest = avg;
        }
    }
    *confidence = highest / score_count;
    return best;
}

void npu_live_service(void)
{
    if (!enabled || (!running && !scheduled))
        return;

    uint32_t step_start = DWT->CYCCNT;
    stai_return_code rc;
    if (scheduled) {
        /* Process one time plane per service call. Never finish encoding
           from a ring that has already advanced to a different window. */
        if (preprocess.paired != scheduled_pair) {
            ++dropped_windows;
            scheduled = false;
            return;
        }
        if (encoded_frames < LIVE_FRAMES) {
            live_encode_frame(&preprocess, encoded_frames, input + encoded_frames * LIVE_CHANNELS * LIVE_PIXELS);
            ++encoded_frames;
            return;
        }
        SCB_CleanDCache_by_Addr(input, LIVE_INPUT_BYTES);
        encode_cycles = DWT->CYCCNT - encode_start;
        step_start = DWT->CYCCNT;
        start_tick = HAL_GetTick();
        start_cycles = step_start;
        max_step_cycles = 0;
        scheduled = false;
        running = true;
        rc = stai_network_run(context, STAI_MODE_ASYNC);
    } else {
        if ((uint32_t)(HAL_GetTick() - start_tick) > TIMEOUT_MS) {
            runtime_fail("timeout", STAI_RUNNING_WFE);
            return;
        }
        /* RunEpochBlock returns immediately while its IRQ is pending, so
           the main thread can keep polling Ethernet and I3C. */
        rc = stai_ext_network_run_continue(context);
    }

    uint32_t cycles = DWT->CYCCNT - step_start;
    if (cycles > max_step_cycles)
        max_step_cycles = cycles;
    if (rc == STAI_RUNNING_WFE || rc == STAI_RUNNING_NO_WFE)
        return;
    if (rc != STAI_DONE) {
        runtime_fail("run", rc);
        return;
    }

    uint32_t us = (uint32_t)((uint64_t)(DWT->CYCCNT - start_cycles) * 1000000U / SystemCoreClock);
    SCB_InvalidateDCache_by_Addr((volatile void *)output, CLASSES);
    float confidence;
    unsigned best = smooth_output(&confidence);
    const char *name = live_class_names[best];
    bool hold = strcmp(name, "goblet_squat_hold") == 0 || strcmp(name, "static_lunge_hold") == 0;
    uint8_t exercise = (strcmp(name, "idle_background") == 0 || strcmp(name, "simple_standing") == 0)
                           ? LIVE_REP_INACTIVE : (uint8_t)best;
    live_reps_label(&reps, exercise, hold);
    uint32_t hold_ms = live_reps_hold_ms(&reps, exercise);
    unsigned prob_milli = (unsigned)(confidence * 1000.0f + 0.5f);
    printf("[NPU LIVE] win=%" PRIu32 " class=%u:%s prob=%u.%03u infer_ms=%" PRIu32 ".%03" PRIu32
           " heap_used=%lu heap_peak=%lu heap_capacity=%lu encode_us=%lu step_us=%lu dropped=%" PRIu32
           " queue_drops=%" PRIu32 " reps=%" PRIu32 " hold_s=%" PRIu32 ".%03" PRIu32 "\r\n",
           win_id, best, name, prob_milli / 1000, prob_milli % 1000,
           us / 1000U, us % 1000U, live_heap_used(), live_heap_peak(), live_heap_capacity(),
           (unsigned long)((uint64_t)encode_cycles * 1000000U / SystemCoreClock),
           (unsigned long)((uint64_t)max_step_cycles * 1000000U / SystemCoreClock),
           dropped_windows, preprocess.queue_drops, live_reps_count(&reps, exercise),
           hold_ms / 1000U, hold_ms % 1000U);
    rc = stai_ext_network_new_inference(context);
    if (rc != STAI_SUCCESS)
        runtime_fail("reset_inference", rc);
    running = false;
}
