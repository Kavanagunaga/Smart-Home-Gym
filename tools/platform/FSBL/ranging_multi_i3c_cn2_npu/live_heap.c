#include "npu_live.h"
#include "live_preprocess.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t __heap_start[], __heap_limit[];
static uintptr_t used, peak;
enum { FLOAT_SLOTS = 10 };
static float frame_maps[FLOAT_SLOTS][LIVE_RAW_PIXELS]
    __attribute__((section(".tof_float_pool"), aligned(32)));
static unsigned slots;

/* Only the vendor transform's buffer object uses this pool. Its full-size
   maps are long-lived. Other sizes and pool overflow use newlib normally. */
void *live_tof_buffer_malloc(size_t bytes)
{
    if (bytes == sizeof(frame_maps[0])) {
        for (unsigned i = 0; i < FLOAT_SLOTS; ++i) {
            unsigned bit = 1U << i;
            if ((slots & bit) == 0) {
                slots |= bit;
                return frame_maps[i];
            }
        }
    }
    return malloc(bytes);
}

static unsigned pool_index(const void *ptr)
{
    uintptr_t offset = (uintptr_t)ptr - (uintptr_t)frame_maps;
    return offset < sizeof(frame_maps) ? offset / sizeof(frame_maps[0]) : FLOAT_SLOTS;
}

void live_tof_buffer_free(void *ptr)
{
    unsigned index = pool_index(ptr);
    if (index < FLOAT_SLOTS)
        slots &= ~(1U << index);
    else
        free(ptr);
}

void *live_tof_buffer_realloc(void *ptr, size_t bytes)
{
    if (pool_index(ptr) == FLOAT_SLOTS)
        return realloc(ptr, bytes);
    if (bytes == sizeof(frame_maps[0]))
        return ptr;
    if (bytes == 0) {
        live_tof_buffer_free(ptr);
        return NULL;
    }
    void *replacement = malloc(bytes);
    if (replacement != NULL) {
        memcpy(replacement, ptr, bytes < sizeof(frame_maps[0]) ? bytes : sizeof(frame_maps[0]));
        live_tof_buffer_free(ptr);
    }
    return replacement;
}

unsigned long live_heap_used(void) { return used; }
unsigned long live_heap_peak(void) { return peak; }
unsigned long live_heap_capacity(void) { return (uintptr_t)__heap_limit - (uintptr_t)__heap_start; }

void live_heap_report(void)
{
    printf("[NPU HEAP] used=%lu peak=%lu capacity=%lu\r\n", live_heap_used(), live_heap_peak(), live_heap_capacity());
}

void *_sbrk(ptrdiff_t delta)
{
    uintptr_t capacity = live_heap_capacity();
    uintptr_t next = used + (uintptr_t)delta;
    /* Check before updating so failed allocations preserve both counters. */
    if ((delta >= 0 && (uintptr_t)delta > capacity - used) ||
        (delta < 0 && (uintptr_t)(-(delta + 1)) + 1 > used)) {
        errno = ENOMEM;
        return (void *)-1;
    }
    void *old = (void *)((uintptr_t)__heap_start + used);
    used = next;
    if (next > peak)
        peak = next;
    return old;
}
