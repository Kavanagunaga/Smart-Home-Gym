#ifndef ETH_E2_RX_DIAG_H
#define ETH_E2_RX_DIAG_H
#include <stdbool.h>
enum {
    ETH_RX_DIAG_IDLE=0, ETH_RX_DIAG_POLL=1, ETH_RX_DIAG_INPUT=2,
    ETH_RX_DIAG_TX_SUBMIT=3, ETH_RX_DIAG_TX_WAIT=4, ETH_RX_DIAG_LINK=5
};
void ethernetif_e2_irq_capture(void); /* RAM only, called BEFORE HAL acknowledges IRQ flags. */
void ethernetif_e2_dump_first_abnormal(void); /* Foreground only; does not clear evidence. */
void ethernetif_e2_tx_poll(void); /* Foreground completion/deadline check; never waits. */
bool ethernetif_e2_tx_idle(void);
#endif
