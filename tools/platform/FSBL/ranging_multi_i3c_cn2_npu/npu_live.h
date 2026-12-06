#ifndef NPU_LIVE_H
#define NPU_LIVE_H

#include <stdint.h>

void npu_live_init(void);
void npu_live_frame(unsigned sensor, const float *depth, uint64_t stamp_us);
void npu_live_service(void);
unsigned long live_heap_used(void);
unsigned long live_heap_peak(void);
unsigned long live_heap_capacity(void);
void live_heap_report(void);

#endif
