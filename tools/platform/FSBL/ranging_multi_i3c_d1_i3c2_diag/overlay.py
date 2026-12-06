#!/usr/bin/env python3
"""Reuse the D1 clock, pin, and transport configuration in a polling-only image."""

import argparse
from pathlib import Path
import re
import runpy

D1 = runpy.run_path(str(Path(__file__).resolve().parent.parent / "dual_d1/overlay.py"))
ROOT = D1["ROOT"]
replace_once = D1["replace_once"]


def function(source, name):
    pattern = rf"^[ \t]*\w[^;\n]*\b{name}\([^;]*?\)\n\{{.*?^\}}\n"
    matches = re.findall(pattern, source, re.M | re.S)
    if len(matches) != 1:
        raise ValueError(f"Expected one definition of {name}, got {len(matches)}")
    return matches[0]


def main_source():
    source = D1["main_source"](True)
    source = replace_once(source, '#include "d1.h"', '#include "diagnostic.h"')
    source = replace_once(source, "  MX_GPIO_Init();\n  d1_gpio_init();",
                          "  i3c2_diag_gpio_init();")
    for name in ("MX_GPIO_Init", "MX_GPDMA1_Init", "MX_DCMIPP_Init",
                 "MX_I3C1_Init", "SystemIsolation_Config"):
        source = replace_once(source, function(source, name), "")
        if name != "MX_GPIO_Init":
            source = replace_once(source, f"  {name}();\n", "")
        source, count = re.subn(rf"^static void {name}\(void\);\n", "", source, flags=re.M)
        if count != 1:
            raise ValueError(f"Missing prototype for {name}")
    source = re.sub(r"^(?:DMA_HandleTypeDef handle_GPDMA1_.*|DCMIPP_HandleTypeDef hdcmipp;|"
                    r"I3C_HandleTypeDef hi3c1;)\n", "", source, flags=re.M)
    source = replace_once(source, "  /* Start the external sensor clock before vl53l9_app() releases XSHUT. */",
                          "  i3c2_diag_pin_attributes();\n  /* Start AP_CLK before releasing Sensor B. */")
    first = source.index("  /* Initialize leds */")
    last = source.index("/* USER CODE BEGIN CLK 1 */", first)
    source = source[:first] + "  i3c2_diag_run();\n}\n" + source[last:]
    return source


def msp_source():
    source = D1["msp_source"]()
    source = replace_once(source, function(source, "HAL_DCMIPP_MspInit"), "")
    source = replace_once(source, function(source, "HAL_DCMIPP_MspDeInit"), "")
    source = replace_once(source, function(source, "HAL_I3C_MspDeInit"), "")
    old = function(source, "HAL_I3C_MspInit")
    begin = old.split("  if(hi3c->Instance==I3C1)")[0]
    bus = old.split("  else if(hi3c->Instance==I3C2)")[1].split("    /* I3C2 DMA Init */")[0]
    source = replace_once(source, old, begin + "  if(hi3c->Instance==I3C2)" + bus + "  }\n}\n")
    source = re.sub(r"^extern DMA_HandleTypeDef.*\n", "", source, flags=re.M)
    return replace_once(source, "    HAL_NVIC_SetPriority(LPUART1_IRQn, 0, 0);\n"
                                "    HAL_NVIC_EnableIRQ(LPUART1_IRQn);\n", "")


def hal_source():
    path = ROOT / "platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_i3c.c"
    source = replace_once(path.read_text(), '#include "stm32n6xx_hal.h"',
                          '#include "stm32n6xx_hal.h"\n#include "diagnostic.h"')
    for name in ("HAL_I3C_Ctrl_Transmit", "HAL_I3C_Ctrl_Receive", "HAL_I3C_Ctrl_DynAddrAssign",
                 "I3C_WaitOnFlagUntilTimeout", "I3C_WaitOnDAAUntilTimeout"):
        old = function(source, name)
        new = re.sub(r"(?m)^( +)LL_I3C_ClearFlag_ERR\(hi3c->Instance\);",
                     r"\1i3c2_diag_latch(hi3c, true);\n\g<0>", old)
        if new == old:
            raise ValueError(f"No ERRF handling in {name}")
        if name in ("HAL_I3C_Ctrl_Transmit", "HAL_I3C_Ctrl_Receive"):
            # Capture coincident FCF/ERRF and timeout/size failures before state restore.
            new = replace_once(new, "      /* Clear frame complete flag */\n      if (",
                               "      i3c2_diag_latch(hi3c, status != HAL_OK);\n"
                               "      /* Clear frame complete flag */\n      if (")
            new = replace_once(new, "      I3C_StateUpdate(hi3c);",
                               "      i3c2_diag_latch(hi3c, status != HAL_OK);\n"
                               "      I3C_StateUpdate(hi3c);")
        if name == "HAL_I3C_Ctrl_DynAddrAssign":
            for command in ("RSTDAA", "ENTDAA"):
                pattern = rf"(?m)^( +)LL_I3C_ControllerHandleCCC\(hi3c->Instance, I3C_BROADCAST_{command},"
                new, count = re.subn(pattern, rf"\1i3c2_diag_ccc(I3C_BROADCAST_{command});\n\g<0>", new)
                if count != 1:
                    raise ValueError(f"Missing DAA submit for {command}")
            for wait in ("I3C_WaitOnFlagUntilTimeout(hi3c, HAL_I3C_FLAG_FCF, RESET, timeout, tickstart)",
                         "I3C_WaitOnDAAUntilTimeout(hi3c, timeout, tickstart)"):
                new, count = re.subn(rf"(?m)^( +)status = {re.escape(wait)};",
                                    r"\g<0>\n\1i3c2_diag_latch(hi3c, status != HAL_OK);", new)
                if count != 1:
                    raise ValueError(f"Missing DAA wait for {wait}")
        source = replace_once(source, old, new)
    # File/line in the generated driver's debug info still identifies this target.
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("main", "msp", "transport", "hal_i3c"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    generate = {"main": main_source, "msp": msp_source, "transport": D1["transport_source"],
                "hal_i3c": hal_source}
    source = generate[args.kind]()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(source)


if __name__ == "__main__":
    main()
