#ifndef DEPTH_E2_PROTOCOL_H
#define DEPTH_E2_PROTOCOL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DEPTH_WIDTH 54U
#define DEPTH_HEIGHT 42U
#define DEPTH_PIXELS (DEPTH_WIDTH * DEPTH_HEIGHT)
#define DEPTH_FRAME_BYTES (DEPTH_PIXELS * 4U)
#define DEPTH_HEADER_BYTES 64U
#define DEPTH_FRAGMENT_BYTES 1200U
#define DEPTH_FRAGMENTS 8U

typedef struct {
    _Alignas(32) float values[DEPTH_PIXELS]; /* CPU-owned, never handed to ETH DMA. */
    uint64_t timestamp_us;
    uint32_t frame_id;
    uint32_t frame_crc;
    bool ready;
} depth_snapshot_t;

typedef struct { uint32_t last; uint64_t high; bool initialized; } depth_tick_t;

uint32_t depth_crc32(const void *data, size_t length);
uint64_t depth_tick_us(depth_tick_t *clock, uint32_t tick_ms);
bool depth_snapshot_capture(depth_snapshot_t *snapshot, const float *values,
                            unsigned width, unsigned height, uint32_t frame_id,
                            uint64_t timestamp_us);
size_t depth_packet_encode(const depth_snapshot_t *snapshot, uint32_t session,
                           unsigned index, uint8_t *out, size_t capacity);
bool depth_control_encode(uint8_t out[24], unsigned kind, uint32_t session,
                          uint32_t frame, uint32_t frame_crc);
bool depth_control_decode(const uint8_t *wire, size_t length, unsigned expected_kind,
                          uint32_t *session, uint32_t *frame, uint32_t *frame_crc);
#endif
