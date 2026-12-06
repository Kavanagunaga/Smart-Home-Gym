#ifndef I3C1_LONG_WIRE_H
#define I3C1_LONG_WIRE_H

#include "stm32n6xx_hal.h"
#include "stm32n6xx_hal_i3c.h"

#include <stdio.h>

typedef enum {
    I3C1_LONG_WIRE_LEGACY,
    I3C1_LONG_WIRE_DAA,
    I3C1_LONG_WIRE_SDR,
    I3C1_LONG_WIRE_SDR_5MHZ,
} i3c1_long_wire_phase_t;

/* Timing counts are for the 200 MHz PCLK1 kernel (5 ns per cycle).
 * AN5879 describes the shared I3C high phase. VL53L9CX DS14879 §4.2
 * limits DAA to 1 MHz and the I3C START OD low interval to 500 ns.
 */
static inline void i3c1_long_wire_timing(I3C_HandleTypeDef *bus, i3c1_long_wire_phase_t phase)
{
    LL_I3C_CtrlBusConfTypeDef *timing = &bus->Init.CtrlBusCharacteristic;
    timing->BusFreeDuration = 0x65U; /* 1012.5 ns with the existing 1.5-cycle hold. */
    timing->BusIdleDuration = 0xC6U; /* 1 us available, 200 us idle. */
    switch (phase) {
    case I3C1_LONG_WIRE_LEGACY:
        timing->SCLI2CHighDuration = 0x9FU; /* 800 ns high + 800 ns low = 625 kHz. */
        timing->SCLODLowDuration = 0x9FU;
        break;
    case I3C1_LONG_WIRE_DAA:
        timing->SCLI2CHighDuration = 0x9FU;
        timing->SCLODLowDuration = 0x59U;   /* 450 ns low in DAA OD and PP. */
        timing->SCLPPLowDuration = 0x59U;
        timing->SCLI3CHighDuration = 0x8BU; /* 700 ns high, about 870 kHz. */
        break;
    case I3C1_LONG_WIRE_SDR:
    case I3C1_LONG_WIRE_SDR_5MHZ:
        timing->SCLODLowDuration = 0x59U;   /* 450 ns open-drain low. */
        /* AN5879: (count + 1) * 5 ns per half-period, 100 or 200 ns. */
        timing->SCLPPLowDuration = phase == I3C1_LONG_WIRE_SDR_5MHZ ? 0x13U : 0x27U;
        timing->SCLI3CHighDuration = timing->SCLPPLowDuration;
        break;
    }
}

static inline void i3c1_long_wire_report(const I3C_HandleTypeDef *bus, const char *phase)
{
    printf("[I3C1 TIMING] sensor=A profile=long-wire phase=%s kernel_hz=%lu"
           " TIMINGR0=0x%08lX TIMINGR1=0x%08lX\n",
           phase, (unsigned long)HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_I3C1),
           (unsigned long)bus->Instance->TIMINGR0, (unsigned long)bus->Instance->TIMINGR1);
}

#endif
