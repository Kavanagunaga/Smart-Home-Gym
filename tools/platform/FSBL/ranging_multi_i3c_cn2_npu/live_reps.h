#ifndef LIVE_REPS_H
#define LIVE_REPS_H

#include "live_preprocess.h"

#define LIVE_REP_INACTIVE UINT8_MAX

typedef struct {
    uint32_t count, started_ms, last_ms, last_rep_ms;
    uint16_t rest_depth, rest_row;
    uint8_t active, candidate, votes, axis, debounce, phase;
    bool negative, hold;
} live_reps_t;

void live_reps_reset(live_reps_t *counter);
void live_reps_label(live_reps_t *counter, uint8_t label, bool hold);
void live_reps_frame(live_reps_t *counter, const live_preprocess_t *frames, uint64_t stamp_us);
uint32_t live_reps_count(const live_reps_t *counter, uint8_t label);
uint32_t live_reps_hold_ms(const live_reps_t *counter, uint8_t label);

#endif
