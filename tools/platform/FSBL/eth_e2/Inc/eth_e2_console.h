#ifndef ETH_E2_CONSOLE_H
#define ETH_E2_CONSOLE_H
#include <stdbool.h>
/* Single foreground owner. No ISR writers and no UART IRQ/DMA changes. */
void eth_e2_console_defer(void);
void eth_e2_console_poll(void);
bool eth_e2_console_failed(void);
void eth_e2_console_stop(void); /* Terminal containment only; drains synchronously. */
#endif
