#include "e3_wire.h"

#include <float.h>
#include <string.h>

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "ZF32 native copy requires LE");
_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 &&
               FLT_MAX_EXP == 128, "ZF32 requires IEEE binary32");

uint32_t e3_crc32(const void *source, size_t size) {
    /* CRC-32/ISO-HDLC, reflected, two four-bit steps per byte. */
    static const uint32_t table[] = {
        0x00000000U, 0x1db71064U, 0x3b6e20c8U, 0x26d930acU,
        0x76dc4190U, 0x6b6b51f4U, 0x4db26158U, 0x5005713cU,
        0xedb88320U, 0xf00f9344U, 0xd6d6a3e8U, 0xcb61b38cU,
        0x9b64c2b0U, 0x86d3d2d4U, 0xa00ae278U, 0xbdbdf21cU,
    };
    const uint8_t *bytes = source;
    uint32_t crc = UINT32_MAX;
    while (size--) {
        crc ^= *bytes++;
        crc = (crc >> 4) ^ table[crc & 15U];
        crc = (crc >> 4) ^ table[crc & 15U];
    }
    return crc ^ UINT32_MAX;
}

bool e3_offer(e3_queue_t *queue, const float *values, uint32_t id, uint64_t stamp) {
    if (queue->count == E3_QUEUE_SLOTS) {
        ++queue->dropped;
        return false;
    }
    e3_frame_t *frame = &queue->frames[(queue->head + queue->count) % E3_QUEUE_SLOTS];
    memcpy(frame->samples, values, sizeof frame->samples);
    frame->frame_id = id;
    frame->timestamp_us = stamp;
    frame->crc = 0; /* Calculated by the sender, outside the transform callback. */
    ++queue->count;
    if (queue->count > queue->high_water) queue->high_water = queue->count;
    return true;
}

e3_frame_t *e3_front(e3_queue_t *queue) {
    return queue->count ? &queue->frames[queue->head] : NULL;
}

void e3_pop(e3_queue_t *queue) {
    if (!queue->count) return;
    queue->head = (queue->head + 1U) % E3_QUEUE_SLOTS;
    --queue->count;
}

static void put16(uint8_t *out, uint16_t value) {
    out[0] = value >> 8;
    out[1] = value;
}

static void put32(uint8_t *out, uint32_t value) {
    put16(out, value >> 16);
    put16(out + 2, value);
}

static uint32_t get32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

size_t e3_fragment(const e3_frame_t *frame, uint32_t session, uint32_t seq,
                   unsigned index, uint8_t out[DEPTH_HEADER_BYTES + DEPTH_FRAGMENT_BYTES]) {
    if (index >= DEPTH_FRAGMENTS || !seq || !session) return 0;
    unsigned offset = index * DEPTH_FRAGMENT_BYTES;
    unsigned bytes = DEPTH_FRAME_BYTES - offset;
    if (bytes > DEPTH_FRAGMENT_BYTES) bytes = DEPTH_FRAGMENT_BYTES;
    memset(out, 0, DEPTH_HEADER_BYTES);
    memcpy(out, "VL9D", 4);
    out[4] = 2;
    out[5] = 1;
    put16(out + 6, 3);
    put16(out + 8, DEPTH_HEADER_BYTES);
    put32(out + 12, session);
    put32(out + 16, frame->frame_id);
    put32(out + 20, (uint32_t)(frame->timestamp_us >> 32));
    put32(out + 24, (uint32_t)frame->timestamp_us);
    put16(out + 28, DEPTH_WIDTH);
    put16(out + 30, DEPTH_HEIGHT);
    put16(out + 32, index);
    put16(out + 34, DEPTH_FRAGMENTS);
    put32(out + 36, offset);
    put16(out + 40, bytes);
    out[42] = 1;
    put32(out + 44, DEPTH_FRAME_BYTES);
    put32(out + 48, frame->crc);
    put32(out + 56, seq);
    memcpy(out + DEPTH_HEADER_BYTES, frame->samples + offset, bytes);
    size_t size = DEPTH_HEADER_BYTES + bytes;
    put32(out + 52, e3_crc32(out, size));
    return size;
}

bool e3_control(const uint8_t wire[24], uint32_t *session, unsigned *kind) {
    if (memcmp(wire, "VL9C", 4) != 0 || wire[4] != 2 ||
        (wire[5] != 1 && wire[5] != 3) || wire[6] != 0 || wire[7] != 24 ||
        get32(wire + 12) || get32(wire + 16)) return false;
    uint8_t copy[24];
    memcpy(copy, wire, 20);
    memset(copy + 20, 0, 4);
    uint32_t id = get32(wire + 8);
    if (!id || e3_crc32(copy, sizeof copy) != get32(wire + 20)) return false;
    *session = id;
    *kind = wire[5];
    return true;
}

void e3_status(uint8_t out[E3_STATUS_BYTES], uint32_t session, bool final,
               const uint32_t fields[E3_STATUS_FIELDS]) {
    memset(out, 0, E3_STATUS_BYTES);
    memcpy(out, "VL9S", 4);
    out[4] = 2;
    out[5] = final ? 2 : 1;
    put16(out + 6, E3_STATUS_BYTES);
    put32(out + 8, session);
    for (unsigned i = 0; i < E3_STATUS_FIELDS; ++i) put32(out + 12 + i * 4, fields[i]);
    put32(out + E3_STATUS_BYTES - 4, e3_crc32(out, E3_STATUS_BYTES));
}
