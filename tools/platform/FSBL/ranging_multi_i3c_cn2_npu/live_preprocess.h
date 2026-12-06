#ifndef LIVE_PREPROCESS_H
#define LIVE_PREPROCESS_H

#include <stdbool.h>
#include <stdint.h>

enum {
    LIVE_RAW_WIDTH = 54, LIVE_RAW_HEIGHT = 42, LIVE_RAW_PIXELS = LIVE_RAW_WIDTH * LIVE_RAW_HEIGHT,
    LIVE_ROWS = 86, LIVE_COLUMNS = 39, LIVE_PIXELS = LIVE_ROWS * LIVE_COLUMNS, LIVE_OVERLAP = 22,
    LIVE_DEPTH_MIN_MM = 300, LIVE_DEPTH_MAX_MM = 3000, LIVE_DEPTH_STEPS = LIVE_OVERLAP - 1,
    LIVE_FRAMES = 32, LIVE_STRIDE = 8, LIVE_MOTION_STRIDE = 6,
    LIVE_CHANNELS = 3, LIVE_INPUT_BYTES = LIVE_FRAMES * LIVE_CHANNELS * LIVE_PIXELS,
    LIVE_PENDING = 4, LIVE_A = 0, LIVE_B = 1
};

typedef struct {
    uint64_t timestamp_us;
    uint16_t depth[LIVE_RAW_PIXELS];
} live_depth_frame_t;

typedef struct live_preprocess live_preprocess_t;
typedef void (*live_pair_fn)(void *, const live_preprocess_t *, uint64_t);

struct live_preprocess {
    uint16_t (*history)[LIVE_PIXELS];
    live_pair_fn on_pair;
    uint64_t latest_us;
    uint32_t paired, queue_drops;
    unsigned cursor, pending_count[2];
    live_depth_frame_t pending[2][LIVE_PENDING];
};

typedef void (*live_window_fn)(void *, const live_preprocess_t *);

void live_push_depth(live_preprocess_t *state, unsigned sensor, uint64_t timestamp_us,
                     const float depth[LIVE_RAW_PIXELS], live_window_fn window, void *context);
void live_flush_depth(live_preprocess_t *state, live_window_fn window, void *context);
void live_encode_frame(const live_preprocess_t *state, unsigned t, int8_t frame[LIVE_CHANNELS * LIVE_PIXELS]);
void live_encode_window(const live_preprocess_t *state, int8_t input[LIVE_INPUT_BYTES]);

#endif
