#!/usr/bin/env python3
"""Generate the 10 MHz AP_CLK variant from the I3C2 diagnostic sources."""

import argparse
from pathlib import Path
import runpy


BASE = Path(__file__).resolve().parent.parent / "ranging_multi_i3c_d1_i3c2_diag"
DIAG = runpy.run_path(str(BASE / "overlay.py"))
replace_once = DIAG["replace_once"]


def main_source():
    source = DIAG["main_source"]()
    source = replace_once(
        source,
        "/* 200 MHz / (15 + 1) = 12.5 MHz on Arduino D11 (PG2). */",
        "/* 200 MHz / (19 + 1) = 10 MHz on Arduino D11 (PG2). */",
    )
    source = replace_once(source, "htim14.Init.Period = 15;", "htim14.Init.Period = 19;")
    return replace_once(source, "sConfigOC.Pulse = 8;", "sConfigOC.Pulse = 10;")


def diagnostic_source():
    source = (BASE / "diagnostic.c").read_text()
    source = replace_once(source, ".ext_clock = 12500000U", ".ext_clock = 10000000U")
    return replace_once(
        source,
        "    started_ms = HAL_GetTick();\n    snapshot_t initial = sample(I3C2->EVR);",
        """    uint32_t kernel_hz = HAL_RCCEx_GetTIMGFreq();
    uint32_t psc = TIM14->PSC;
    uint32_t arr = TIM14->ARR;
    uint32_t ccr1 = TIM14->CCR1;
    uint32_t ap_clk_hz = kernel_hz / (psc + 1U) / (arr + 1U);
    printf("[AP_CLK] TIM14_kernel_hz=%" PRIu32 " PSC=%" PRIu32 " ARR=%" PRIu32
           " CCR1=%" PRIu32 " calculated_hz=%" PRIu32 " sensor_ext_clock_hz=%" PRIu32 "\\n",
           kernel_hz, psc, arr, ccr1, ap_clk_hz, sensor.ext_clock);
    started_ms = HAL_GetTick();
    snapshot_t initial = sample(I3C2->EVR);""",
    )


def main():
    generators = {
        "main": main_source,
        "msp": DIAG["msp_source"],
        "transport": DIAG["D1"]["transport_source"],
        "hal_i3c": DIAG["hal_source"],
        "diagnostic": diagnostic_source,
    }
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=generators)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = generators[args.kind]()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(source)


if __name__ == "__main__":
    main()
