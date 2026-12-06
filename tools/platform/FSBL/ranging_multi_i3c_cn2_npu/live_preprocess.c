#include "live_preprocess.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

enum {
    OVERLAP = LIVE_OVERLAP, B_SHIFT = 3, A_SEAM = LIVE_RAW_WIDTH - OVERLAP, BLEND_GATE_MM = 250,
    INVALID_MM = 12000, MIN_MM = LIVE_DEPTH_MIN_MM, MAX_MM = LIVE_DEPTH_MAX_MM, DEPTH_SPAN = MAX_MM - MIN_MM,
    DEPTH_STEPS = LIVE_DEPTH_STEPS, PACKED_SPAN = DEPTH_SPAN * DEPTH_STEPS,
    MAX_SKEW_US = 50000, LOOKAHEAD_US = 100000, EXPIRY_US = LOOKAHEAD_US + MAX_SKEW_US / 2
};

_Static_assert(PACKED_SPAN < UINT16_MAX, "packed depth must leave space for the invalid sentinel");
_Static_assert(LIVE_ROWS == 2 * LIVE_RAW_WIDTH - OVERLAP && LIVE_COLUMNS == LIVE_RAW_HEIGHT - B_SHIFT,
               "stitch dimensions differ from calibration");

static float clip(float value, float lower, float upper)
{
    return fminf(fmaxf(value, lower), upper);
}

static uint16_t to_mm(float value)
{
    if (!(value > 0.0f && value < INVALID_MM))
        return INVALID_MM;
    return (uint16_t)clip(nearbyintf(value), 1.0f, INVALID_MM - 1);
}

static uint16_t portrait_at(const uint16_t *depth, unsigned row, unsigned col)
{
    return depth[(LIVE_RAW_HEIGHT - 1 - col) * LIVE_RAW_WIDTH + row];
}

static bool valid_mm(uint16_t value)
{
    return value > 0 && value < INVALID_MM;
}

static void stitch(const uint16_t *a, const uint16_t *b, uint16_t *dest)
{
    for (unsigned row = 0; row < LIVE_ROWS; ++row) {
        for (unsigned col = 0; col < LIVE_COLUMNS; ++col) {
            uint16_t upper = row < LIVE_RAW_WIDTH ? portrait_at(a, row, col + B_SHIFT) : INVALID_MM;
            uint16_t lower = row >= A_SEAM ? portrait_at(b, row - A_SEAM, col) : INVALID_MM;
            float depth = INVALID_MM;
            if (valid_mm(upper) && valid_mm(lower)) {
                const int delta = (int)upper - lower;
                const float w = (float)(row - A_SEAM) / DEPTH_STEPS;
                depth = delta >= -BLEND_GATE_MM && delta <= BLEND_GATE_MM
                    ? upper * (1.0f - w) + lower * w : fminf(upper, lower);
            } else if (valid_mm(upper)) {
                depth = upper;
            } else if (valid_mm(lower)) {
                depth = lower;
            }

            /* Clipped depth at 1/21 mm resolution. The fractional seam is
               representable without rounding back to whole millimetres. */
            *dest++ = depth == INVALID_MM ? UINT16_MAX
                : (uint16_t)nearbyintf((clip(depth, MIN_MM, MAX_MM) - MIN_MM) * DEPTH_STEPS);
        }
    }
}

typedef struct {
    unsigned sensor, index;
    uint64_t time;
} frame_ref_t;

typedef struct {
    unsigned a, b;
    uint64_t time;
} pair_ref_t;

static unsigned ordered_frames(const live_preprocess_t *state, frame_ref_t *frames)
{
    unsigned count = 0;
    for (unsigned sensor = LIVE_A; sensor <= LIVE_B; ++sensor) {
        for (unsigned i = 0; i < state->pending_count[sensor]; ++i) {
            uint64_t ts = state->pending[sensor][i].timestamp_us;
            unsigned j = count++;
            while (j > 0 && frames[j - 1].time > ts) {
                frames[j] = frames[j - 1];
                --j;
            }
            frames[j] = (frame_ref_t){sensor, i, ts};
        }
    }
    return count;
}

static unsigned select_pairs(frame_ref_t *frames, unsigned count, pair_ref_t *pairs)
{
    unsigned matched = 0;
    while (count >= 2) {
        unsigned left = count;
        uint64_t best = MAX_SKEW_US + 1U;
        /* Same greedy closest-first rule and tie order as align.py.
           The nearest distinct sensors must be adjacent after sorting. */
        for (unsigned i = 0; i + 1 < count; ++i) {
            uint64_t skew = frames[i + 1].time - frames[i].time;
            if (frames[i].sensor != frames[i + 1].sensor && skew < best) {
                left = i;
                best = skew;
            }
        }
        if (left == count)
            break;

        unsigned right = left + 1;
        unsigned a = frames[left].sensor == LIVE_A ? left : right;
        unsigned b = left + right - a;
        pair_ref_t pair = {frames[a].index, frames[b].index, frames[left].time + best / 2};
        unsigned j = matched++;
        while (j > 0) {
            pair_ref_t previous = pairs[j - 1];
            if (previous.time < pair.time || (previous.time == pair.time && previous.a < pair.a))
                break;
            pairs[j] = previous;
            --j;
        }
        pairs[j] = pair;
        memmove(&frames[left], &frames[right + 1], (count - right - 1) * sizeof(*frames));
        count -= 2;
    }
    return matched;
}

static void deliver_pairs(live_preprocess_t *state, uint64_t cutoff, bool flush,
                          live_window_fn window, void *context)
{
    frame_ref_t frames[2 * LIVE_PENDING];
    pair_ref_t pairs[LIVE_PENDING];
    unsigned count = select_pairs(frames, ordered_frames(state, frames), pairs);
    bool used[2][LIVE_PENDING] = {{false}};
    for (unsigned i = 0; i < count && pairs[i].time <= cutoff; ++i) {
        const pair_ref_t pair = pairs[i];
        used[LIVE_A][pair.a] = used[LIVE_B][pair.b] = true;
        stitch(state->pending[LIVE_A][pair.a].depth, state->pending[LIVE_B][pair.b].depth,
               state->history[state->cursor]);
        state->cursor = (state->cursor + 1) % LIVE_FRAMES;
        ++state->paired;
        if (state->on_pair)
            state->on_pair(context, state, pair.time);
        if (state->paired >= LIVE_FRAMES && state->paired % LIVE_STRIDE == 0)
            window(context, state);
    }

    for (unsigned sensor = LIVE_A; sensor <= LIVE_B; ++sensor) {
        unsigned kept = 0;
        for (unsigned i = 0; !flush && i < state->pending_count[sensor]; ++i) {
            live_depth_frame_t *frame = &state->pending[sensor][i];
            bool expired = cutoff >= MAX_SKEW_US / 2 && frame->timestamp_us <= cutoff - MAX_SKEW_US / 2;
            if (!used[sensor][i] && !expired) {
                if (kept != i)
                    state->pending[sensor][kept] = *frame;
                ++kept;
            }
        }
        state->pending_count[sensor] = kept;
    }
}

void live_push_depth(live_preprocess_t *state, unsigned sensor, uint64_t timestamp_us,
                     const float depth[LIVE_RAW_PIXELS], live_window_fn window, void *context)
{
    if (state->latest_us >= EXPIRY_US && timestamp_us <= state->latest_us - EXPIRY_US)
        return;
    unsigned count = state->pending_count[sensor];
    if (count == LIVE_PENDING) {
        ++state->queue_drops;
        return;
    }
    live_depth_frame_t *frame = &state->pending[sensor][count];
    frame->timestamp_us = timestamp_us;
    for (unsigned i = 0; i < LIVE_RAW_PIXELS; ++i)
        frame->depth[i] = to_mm(depth[i]);
    ++state->pending_count[sensor];
    if (timestamp_us > state->latest_us)
        state->latest_us = timestamp_us;
    if (state->latest_us >= LOOKAHEAD_US)
        deliver_pairs(state, state->latest_us - LOOKAHEAD_US, false, window, context);
}

void live_flush_depth(live_preprocess_t *state, live_window_fn window, void *context)
{
    deliver_pairs(state, state->latest_us, true, window, context);
}

static int8_t to_s8(float value)
{
    const float scale = 0.00392156885936856f;
    return (int8_t)((int)nearbyintf(clip(value, 0.0f, 1.0f) / scale) - 128);
}

void live_encode_frame(const live_preprocess_t *state, unsigned t, int8_t out[LIVE_CHANNELS * LIVE_PIXELS])
{
    const uint16_t *depth = state->history[(state->cursor + t) % LIVE_FRAMES];
    const uint16_t *previous = t < LIVE_MOTION_STRIDE ? NULL
        : state->history[(state->cursor + t - LIVE_MOTION_STRIDE) % LIVE_FRAMES];
    for (unsigned i = 0; i < LIVE_PIXELS; ++i) {
        bool valid = depth[i] != UINT16_MAX;
        float norm = valid ? (float)depth[i] / PACKED_SPAN : 0.0f;
        out[i] = to_s8(norm);
        out[LIVE_PIXELS + i] = valid ? INT8_MAX : INT8_MIN;
        float motion = 0.0f;
        if (valid && previous && previous[i] != UINT16_MAX) {
            float older = (float)previous[i] / PACKED_SPAN;
            motion = (norm - older + 0.20f) / 0.40f;
        }
        out[2 * LIVE_PIXELS + i] = to_s8(motion);
    }
}

void live_encode_window(const live_preprocess_t *state, int8_t input[LIVE_INPUT_BYTES])
{
    for (unsigned t = 0; t < LIVE_FRAMES; ++t)
        live_encode_frame(state, t, input + t * LIVE_CHANNELS * LIVE_PIXELS);
}
