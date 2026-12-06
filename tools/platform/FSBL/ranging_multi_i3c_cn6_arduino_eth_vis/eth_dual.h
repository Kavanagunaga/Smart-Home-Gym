#ifndef ETH_DUAL_H
#define ETH_DUAL_H

#include "e3_wire.h"

#define DUAL_STATUS_BYTES (E3_STATUS_BYTES + 4U)

size_t dual_fragment(const e3_frame_t *frame, unsigned sensor, uint32_t session,
                     uint32_t sequence, unsigned index,
                     uint8_t out[DEPTH_HEADER_BYTES + DEPTH_FRAGMENT_BYTES]);
void dual_status(uint8_t out[DUAL_STATUS_BYTES], unsigned sensor, uint32_t session,
                 bool final, const uint32_t fields[E3_STATUS_FIELDS]);

void eth_dual_network_init(void);
void eth_dual_service(void);
void eth_dual_delay(uint32_t ms);
int eth_dual_ack_frame(uint8_t id, void *device, uint8_t *raw, uint16_t size);
void eth_dual_contain(void);
void eth_dual_capture(unsigned sensor, uint32_t gaps);
void eth_dual_offer(unsigned sensor, const float *depth, uint32_t frame, uint64_t stamp_us);
void eth_dual_transform_profile(uint32_t cycles);

#endif
