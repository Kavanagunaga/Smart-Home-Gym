#ifndef E3_WIRE_H
#define E3_WIRE_H
#include "depth_protocol.h"

#define E3_QUEUE_SLOTS 2U
#define E3_STATUS_FIELDS 20U
#define E3_STATUS_BYTES (16U + 4U * E3_STATUS_FIELDS)

typedef struct {
    _Alignas(32) uint8_t samples[DEPTH_FRAME_BYTES];
    uint64_t timestamp_us;
    uint32_t frame_id;
    uint32_t crc;
} e3_frame_t;

typedef struct {
    e3_frame_t frames[E3_QUEUE_SLOTS];
    unsigned head, count, high_water;
    uint32_t dropped;
} e3_queue_t;

bool e3_offer(e3_queue_t *queue, const float *values, uint32_t id, uint64_t stamp);
e3_frame_t *e3_front(e3_queue_t *queue);
void e3_pop(e3_queue_t *queue);
uint32_t e3_crc32(const void *source, size_t size);
size_t e3_fragment(const e3_frame_t *frame, uint32_t session, uint32_t seq,
                   unsigned index, uint8_t out[DEPTH_HEADER_BYTES + DEPTH_FRAGMENT_BYTES]);
bool e3_control(const uint8_t wire[24], uint32_t *session, unsigned *kind);
void e3_status(uint8_t out[E3_STATUS_BYTES], uint32_t session, bool final,
               const uint32_t fields[E3_STATUS_FIELDS]);

#endif
