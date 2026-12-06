#ifndef D1_I3C2_DIAGNOSTIC_H
#define D1_I3C2_DIAGNOSTIC_H

#include "main.h"
#include <stdbool.h>

void i3c2_diag_gpio_init(void);
void i3c2_diag_pin_attributes(void);
_Noreturn void i3c2_diag_run(void);

/* Called by this target's generated HAL copy, before event acknowledgement. */
void i3c2_diag_ccc(uint32_t command);
void i3c2_diag_latch(const I3C_HandleTypeDef *bus, bool failed);

#endif
