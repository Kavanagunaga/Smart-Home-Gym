#ifndef NPU_MEMORY_H
#define NPU_MEMORY_H

#include <stdbool.h>

typedef void (*npu_failure_fn)(const char *stage, unsigned long code);
void npu_configure_memory(bool lower_sram2, npu_failure_fn fail);

#endif
