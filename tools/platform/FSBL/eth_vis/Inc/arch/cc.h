#ifndef ETH_E1_ARCH_CC_H
#define ETH_E1_ARCH_CC_H
#include <stdio.h>
#include <stdint.h>
#define BYTE_ORDER LITTLE_ENDIAN
#define LWIP_PLATFORM_DIAG(x) do { printf x; } while (0)
_Noreturn void eth_e1_assert(const char *message);
#define LWIP_PLATFORM_ASSERT(x) eth_e1_assert(x)
/* All fixed lwIP pool arrays share the explicitly reserved, noncacheable island. */
#define LWIP_DECLARE_MEMORY_ALIGNED(name, size) \
    uint8_t name[LWIP_MEM_ALIGN_BUFFER(size)] __attribute__((section(".eth_data.pools"), aligned(32)))
#endif
