/* VL9D v1: explicit network-order integers and IEEE754 little-endian samples. */
#include "depth_protocol.h"
#include <float.h>
#include <string.h>

_Static_assert(sizeof(float)==4 && FLT_RADIX==2 && FLT_MANT_DIG==24 && FLT_MAX_EXP==128,
               "ZF32 requires IEEE754 binary32");
_Static_assert(DEPTH_FRAME_BYTES==9072 && DEPTH_HEADER_BYTES==64,"wire size changed");

static uint32_t crc_byte(uint32_t crc, uint8_t byte) {
    crc ^= byte;
    for (unsigned bit=0;bit<8;++bit) crc=(crc>>1)^((0U-(crc&1U))&0xedb88320U);
    return crc;
}

uint32_t depth_crc32(const void *data, size_t length) {
    const uint8_t *bytes=data;
    uint32_t crc=0xffffffffU;
    for (size_t i=0;i<length;++i) crc=crc_byte(crc,bytes[i]);
    return crc^0xffffffffU;
}

static void be16(uint8_t *out, uint16_t value) { out[0]=value>>8; out[1]=value; }
static void be32(uint8_t *out, uint32_t value) {
    out[0]=value>>24; out[1]=value>>16; out[2]=value>>8; out[3]=value;
}
static uint32_t from_be32(const uint8_t *in) {
    return ((uint32_t)in[0]<<24)|((uint32_t)in[1]<<16)|((uint32_t)in[2]<<8)|in[3];
}
static void float_le(uint8_t *out, const float *sample) {
    uint32_t bits;
    memcpy(&bits,sample,4); /* No float conversion: preserve NaN payloads and invalid bits. */
    out[0]=bits; out[1]=bits>>8; out[2]=bits>>16; out[3]=bits>>24;
}

uint64_t depth_tick_us(depth_tick_t *clock, uint32_t tick_ms) {
    if (clock->initialized && tick_ms<clock->last) clock->high+=UINT64_C(1)<<32;
    clock->initialized=true; clock->last=tick_ms;
    return (clock->high+tick_ms)*1000U;
}

bool depth_snapshot_capture(depth_snapshot_t *snapshot, const float *values,
                            unsigned width, unsigned height, uint32_t frame_id,
                            uint64_t timestamp_us) {
    if (snapshot==NULL || values==NULL || snapshot->ready ||
        width!=DEPTH_WIDTH || height!=DEPTH_HEIGHT || timestamp_us%1000U!=0U) return false;
    memcpy(snapshot->values,values,DEPTH_FRAME_BYTES);
    snapshot->frame_id=frame_id;
    snapshot->timestamp_us=timestamp_us;
    uint32_t crc=0xffffffffU;
    for (unsigned i=0;i<DEPTH_PIXELS;++i) {
        uint8_t little[4]; float_le(little,&snapshot->values[i]);
        for (unsigned j=0;j<4;++j) crc=crc_byte(crc,little[j]);
    }
    snapshot->frame_crc=crc^0xffffffffU;
    snapshot->ready=true; /* Published only after copy and checksum are complete. */
    return true;
}

size_t depth_packet_encode(const depth_snapshot_t *snapshot, uint32_t session,
                           unsigned index, uint8_t *out, size_t capacity) {
    if (snapshot==NULL || !snapshot->ready || !session || index>=DEPTH_FRAGMENTS || out==NULL) return 0;
    unsigned offset=index*DEPTH_FRAGMENT_BYTES;
    unsigned bytes=DEPTH_FRAME_BYTES-offset;
    if (bytes>DEPTH_FRAGMENT_BYTES) bytes=DEPTH_FRAGMENT_BYTES;
    if (capacity<DEPTH_HEADER_BYTES+bytes) return 0;
    memset(out,0,DEPTH_HEADER_BYTES);
    memcpy(out,"VL9D",4); out[4]=1; out[5]=1; be16(out+6,3); be16(out+8,64);
    be32(out+12,session); be32(out+16,snapshot->frame_id);
    be32(out+20,(uint32_t)(snapshot->timestamp_us>>32));
    be32(out+24,(uint32_t)snapshot->timestamp_us);
    be16(out+28,DEPTH_WIDTH); be16(out+30,DEPTH_HEIGHT);
    be16(out+32,index); be16(out+34,DEPTH_FRAGMENTS); be32(out+36,offset);
    be16(out+40,bytes); out[42]=1; be32(out+44,DEPTH_FRAME_BYTES);
    be32(out+48,snapshot->frame_crc);
    for (unsigned i=0;i<bytes/4;++i) float_le(out+64+i*4,&snapshot->values[offset/4+i]);
    be32(out+52,depth_crc32(out,64+bytes));
    return 64+bytes;
}

bool depth_control_encode(uint8_t out[24], unsigned kind, uint32_t session,
                          uint32_t frame, uint32_t frame_crc) {
    if (out==NULL || !session || (kind!=1 && kind!=2) || (kind==1 && (frame || frame_crc))) return false;
    memset(out,0,24); memcpy(out,"VL9C",4); out[4]=1; out[5]=kind; be16(out+6,24);
    be32(out+8,session); be32(out+12,frame); be32(out+16,frame_crc);
    be32(out+20,depth_crc32(out,24));
    return true;
}

bool depth_control_decode(const uint8_t *wire, size_t length, unsigned expected_kind,
                          uint32_t *session, uint32_t *frame, uint32_t *frame_crc) {
    if (wire==NULL || length!=24 || session==NULL || frame==NULL || frame_crc==NULL ||
        (expected_kind!=1 && expected_kind!=2) || memcmp(wire,"VL9C",4)!=0 || wire[4]!=1 ||
        wire[5]!=expected_kind || wire[6]!=0 || wire[7]!=24) return false;
    uint8_t copy[24]; memcpy(copy,wire,24); memset(copy+20,0,4);
    if (depth_crc32(copy,24)!=from_be32(wire+20)) return false;
    uint32_t s=from_be32(wire+8), f=from_be32(wire+12), c=from_be32(wire+16);
    if (!s || (expected_kind==1 && (f || c))) return false;
    *session=s; *frame=f; *frame_crc=c;
    return true;
}
