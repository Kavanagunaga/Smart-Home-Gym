#include "live_reps.h"

#include <stdlib.h>

enum {
    BIN_MM = 100, BIN_STEPS = BIN_MM * LIVE_DEPTH_STEPS,
    BINS = (LIVE_DEPTH_MAX_MM - LIVE_DEPTH_MIN_MM) / BIN_MM,
    MIN_POINTS = 16, ROW_Q = 16, MIN_MOTION_MM = 6,
    SUBJECT_ROWS = LIVE_ROWS - 12, ARM_POINTS = 4,
    DEPTH_EXCURSION = 100, ROW_EXCURSION = 3 * ROW_Q,
    DEBOUNCE = 2, MIN_AWAY_MS = 350, MIN_REP_MS = 650, MAX_AWAY_MS = 8000, MAX_GAP_MS = 250,
    RESEED_GAP_MS = 1000, HOLD_DEPTH_MM = 75, HOLD_ROW = 2 * ROW_Q, HOLD_MOTION_MM = 25,
};

enum { SEED, REST, EXCURSION, REARM, HOLDING };

typedef struct {
    uint16_t depth, row, motion;
} rep_signal_t;

static bool foreground(const uint16_t *current, const uint16_t *past, rep_signal_t *signal)
{
    /* Find the near part of the depth distribution without a background map.
       Skip the floor edge and pixels clipped at either range limit. */
    uint16_t bins[BINS] = {0};
    unsigned total = 0;
    for (unsigned r = 1; r < SUBJECT_ROWS; r += 2) {
        for (unsigned c = 3; c < LIVE_COLUMNS - 3; c += 2) {
            unsigned d = current[r * LIVE_COLUMNS + c];
            if (d && d < BINS * BIN_STEPS) {
                ++bins[d / BIN_STEPS];
                ++total;
            }
        }
    }
    if (total < MIN_POINTS)
        return false;

    unsigned rank = total / 10;
    unsigned near = 0;
    while (bins[near] <= rank)
        rank -= bins[near++];
    unsigned cutoff = near + 4;
    if (cutoff > BINS)
        cutoff = BINS;
    cutoff *= BIN_STEPS;

    unsigned count = 0, rows = 0, depths = 0, motion = 0, motion_points = 0;
    unsigned arm[ARM_POINTS] = {cutoff, cutoff, cutoff, cutoff};
    for (unsigned r = 1; r < SUBJECT_ROWS; r += 2) {
        for (unsigned c = 3; c < LIVE_COLUMNS - 3; c += 2) {
            unsigned i = r * LIVE_COLUMNS + c;
            unsigned d = current[i], old = past[i];
            bool valid = d && d < cutoff, previous = old && old < cutoff;
            if (valid) {
                ++count;
                rows += r;
                depths += d;
                /* Track near returns beside the torso so a curl does not
                   disappear in the full-body depth mean. */
                if (r >= 17 && r < 57 && (c < 15 || c > 23)) {
                    unsigned candidate = d;
                    for (unsigned j = 0; j < ARM_POINTS; ++j) {
                        if (candidate < arm[j]) {
                            unsigned farther = arm[j];
                            arm[j] = candidate;
                            candidate = farther;
                        }
                    }
                }
            }
            if (valid || previous) {
                motion += (unsigned)abs((int)(valid ? d : cutoff) - (int)(previous ? old : cutoff));
                ++motion_points;
            }
        }
    }
    const unsigned sampled = (SUBJECT_ROWS / 2) * ((LIVE_COLUMNS - 5) / 2);
    if (count < MIN_POINTS || count * 4 > sampled * 3)
        return false;
    signal->depth = arm[ARM_POINTS - 1] < cutoff
                        ? (arm[0] + arm[1] + arm[2] + arm[3]) / (ARM_POINTS * LIVE_DEPTH_STEPS)
                        : depths / (count * LIVE_DEPTH_STEPS);
    signal->row = rows * ROW_Q / count;
    signal->motion = motion / (motion_points * LIVE_DEPTH_STEPS);
    return true;
}

static void interrupt(live_reps_t *counter)
{
    if (counter->phase != SEED)
        counter->phase = REARM;
    counter->debounce = 0;
}

void live_reps_reset(live_reps_t *counter)
{
    *counter = (live_reps_t){.active = LIVE_REP_INACTIVE, .candidate = LIVE_REP_INACTIVE};
}

void live_reps_label(live_reps_t *counter, uint8_t label, bool hold)
{
    if (label != counter->candidate) {
        counter->candidate = label;
        counter->votes = 0;
        interrupt(counter);
    }
    if (label != counter->active && ++counter->votes >= DEBOUNCE) {
        counter->active = label;
        counter->count = 0;
        counter->hold = hold;
        counter->phase = SEED;
    }
}

uint32_t live_reps_count(const live_reps_t *counter, uint8_t label)
{
    return !counter->hold && label != LIVE_REP_INACTIVE && label == counter->active ? counter->count : 0;
}

uint32_t live_reps_hold_ms(const live_reps_t *counter, uint8_t label)
{
    return counter->phase == HOLDING && label == counter->active && label == counter->candidate
               ? counter->last_ms - counter->started_ms : 0;
}

void live_reps_frame(live_reps_t *counter, const live_preprocess_t *frames, uint64_t stamp_us)
{
    if (counter->active == LIVE_REP_INACTIVE || counter->active != counter->candidate ||
        frames->paired <= LIVE_MOTION_STRIDE)
        return;
    unsigned now = (uint32_t)(stamp_us / 1000U);
    unsigned current = (frames->cursor + LIVE_FRAMES - 1) % LIVE_FRAMES;
    unsigned past = (current + LIVE_FRAMES - LIVE_MOTION_STRIDE) % LIVE_FRAMES;
    rep_signal_t signal;
    if (!foreground(frames->history[current], frames->history[past], &signal)) {
        interrupt(counter);
        return;
    }

    unsigned gap = now - counter->last_ms;
    if (gap > MAX_GAP_MS)
        interrupt(counter);
    if (!counter->hold && gap > RESEED_GAP_MS)
        counter->phase = SEED;
    counter->last_ms = now;
    if (counter->phase == SEED) {
        if (counter->hold && signal.motion > HOLD_MOTION_MM)
            return;
        counter->rest_depth = signal.depth;
        counter->rest_row = signal.row;
        counter->phase = REARM;
        counter->debounce = 1;
        return;
    }

    int depth_delta = (int)signal.depth - counter->rest_depth;
    int row_delta = (int)signal.row - counter->rest_row;
    unsigned depth = (unsigned)abs(depth_delta), row = (unsigned)abs(row_delta);
    if (counter->hold) {
        if (depth > HOLD_DEPTH_MM || row > HOLD_ROW)
            interrupt(counter);
        else if (counter->phase == REARM && signal.motion <= HOLD_MOTION_MM) {
            if (++counter->debounce >= DEBOUNCE) {
                counter->started_ms = now;
                counter->phase = HOLDING;
            }
        } else if (counter->phase == REARM) {
            counter->debounce = 0;
        }
        return;
    }

    bool neutral = depth <= DEPTH_EXCURSION / 2 && row <= ROW_EXCURSION / 2;
    if (counter->phase == EXCURSION || counter->phase == REARM) {
        bool complete = counter->phase == EXCURSION;
        unsigned elapsed = now - counter->started_ms;
        if (complete && elapsed > MAX_AWAY_MS) {
            interrupt(counter);
            return;
        }
        counter->debounce = neutral ? counter->debounce + 1 : 0;
        if (counter->debounce >= DEBOUNCE) {
            if (complete && elapsed >= MIN_AWAY_MS &&
                (!counter->count || now - counter->last_rep_ms >= MIN_REP_MS)) {
                ++counter->count;
                counter->last_rep_ms = now;
            }
            counter->phase = REST;
            counter->debounce = 0;
        }
        return;
    }

    /* After the first cycle, keep its axis and side of rest for this exercise.
       A return overshoot or a second lobe around a mid-motion reference
       cannot re-arm the counter on the opposite side. */
    unsigned axis = counter->count ? counter->axis : row * DEPTH_EXCURSION > depth * ROW_EXCURSION;
    bool negative = (axis ? row_delta : depth_delta) < 0;
    bool moved = (axis ? row >= ROW_EXCURSION : depth >= DEPTH_EXCURSION) &&
                 signal.motion >= MIN_MOTION_MM && (!counter->count || negative == counter->negative);
    if (!moved) {
        counter->debounce = 0;
        return;
    }
    if (!counter->debounce || counter->axis != axis || counter->negative != negative) {
        counter->axis = axis;
        counter->negative = negative;
        counter->started_ms = now;
        counter->debounce = 0;
    }
    if (++counter->debounce >= DEBOUNCE) {
        counter->phase = EXCURSION;
        counter->debounce = 0;
    }
}
