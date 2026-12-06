/* E2-only strong override of common syscalls.c's weak, blocking _write.
 * ToF/startup logging is unchanged. Once RX is enabled, printf only copies to
 * CPU-owned RAM; service() feeds the existing UART without waiting for TX space.
 */
#include "main.h"
#include "eth_e2_console.h"
#include <errno.h>
#include <stdint.h>

extern UART_HandleTypeDef hlpuart1;
extern int __io_putchar(int ch);
static char queue[4096];
static unsigned head, tail, count;
static bool deferred, overflow;

int _write(int file, char *ptr, int len) {
    (void)file;
    if (len<0) { errno=EINVAL; return -1; }
    if (!deferred) {
        for (int i=0;i<len;++i) __io_putchar((unsigned char)ptr[i]);
        return len;
    }
    if ((unsigned)len>sizeof queue-count) {
        overflow=true; errno=ENOSPC; return -1; /* Never silently discard diagnostics. */
    }
    for (int i=0;i<len;++i) {
        queue[head]=ptr[i]; head=(head+1U)%sizeof queue;
    }
    count+=(unsigned)len;
    return len;
}

void eth_e2_console_defer(void) { deferred=true; }
bool eth_e2_console_failed(void) { return overflow; }

void eth_e2_console_poll(void) {
    for (unsigned budget=0;budget<16U && count!=0U;++budget) {
        if (__HAL_UART_GET_FLAG(&hlpuart1,UART_FLAG_TXE)==RESET) break;
        hlpuart1.Instance->TDR=(uint8_t)queue[tail];
        tail=(tail+1U)%sizeof queue; --count;
    }
}

void eth_e2_console_stop(void) {
    /* Called only after terminal ETH IRQ containment. No return to networking. */
    deferred=false;
    while (count!=0U) {
        __io_putchar((unsigned char)queue[tail]);
        tail=(tail+1U)%sizeof queue; --count;
    }
}
