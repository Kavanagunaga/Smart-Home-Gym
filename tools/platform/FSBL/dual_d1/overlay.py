#!/usr/bin/env python3
"""Generate D1-only sources from the existing Stage 4 implementation."""

from pathlib import Path
import argparse
import re

ROOT = Path(__file__).resolve().parents[3]
MAIN = ROOT / "platform/FSBL/Core/Src/main.c"
EVENT = ROOT / "interface/platform/platform_utils.c"
TRANSPORT = ROOT / "interface/vl53l9/vl53l9_platform.c"


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"D1 source anchor changed: {old!r}")
    return text.replace(old, new, 1)


def main_source(dual_i3c=False):
    source = MAIN.read_text()
    source = replace_once(source, '#include "main.h"', '#include "main.h"\n#include "d1.h"')
    source = replace_once(source, "extern void vl53l9_app(void);\n", "")
    source = replace_once(source, "    vl53l9_app();", "    d1_app();")
    source = replace_once(source, "  MX_GPIO_Init();", "  MX_GPIO_Init();\n  d1_gpio_init();")
    source = replace_once(source, "  HAL_NVIC_EnableIRQ(INTR_ARD_EXTI_IRQn);\n", "")
    source = replace_once(source, "hi3c1.Init.CtrlBusCharacteristic.BusFreeDuration = 0x27;",
                          "hi3c1.Init.CtrlBusCharacteristic.BusFreeDuration = 0x33; /* Mixed bus tBUF. */")
    if dual_i3c:
        source = replace_once(source, "hi3c2.Init.CtrlBusCharacteristic.BusFreeDuration = 0x27;",
                              "hi3c2.Init.CtrlBusCharacteristic.BusFreeDuration = 0x33; /* Mixed bus tBUF. */")
        for old, new in ((10, 7), (11, 8)):
            source = replace_once(source,
                f"HAL_GPIO_ConfigPinAttributes(GPIOB,GPIO_PIN_{old},GPIO_PIN_SEC|GPIO_PIN_NPRIV);",
                f"HAL_GPIO_ConfigPinAttributes(GPIOH,GPIO_PIN_{new},GPIO_PIN_SEC|GPIO_PIN_NPRIV);")
        return source

    source = replace_once(source, "  MX_I3C2_Init();\n", "")
    source = replace_once(source, "static void MX_I3C2_Init(void);\n", "")
    source, count = re.subn(r"static void MX_I3C2_Init\(void\)\n\{.*?\n\}\n", "", source, flags=re.S)
    if count != 1:
        raise ValueError("D1 I3C2 initialization anchor changed")
    for channel in range(3):
        pair = (
            f"    HAL_NVIC_SetPriority(GPDMA1_Channel{channel}_IRQn, 0, 0);\n"
            f"    HAL_NVIC_EnableIRQ(GPDMA1_Channel{channel}_IRQn);\n"
        )
        source = replace_once(source, pair, "")
    source, count = re.subn(r"  /\* set GPDMA1 channel [0-2] used by I3C2 \*/\n.{1,500}?\n  \}\n", "", source, flags=re.S)
    if count != 3:
        raise ValueError("D1 I3C2 DMA attribute anchors changed")
    return source


def event_source():
    source = EVENT.read_text()
    source = replace_once(source, "void HAL_GPIO_EXTI_Falling_Callback(uint16_t GPIO_Pin) {",
                          "void HAL_GPIO_EXTI_Falling_Callback(uint16_t GPIO_Pin) {\n    d1_record_falling(GPIO_Pin);")
    source = replace_once(source, "p_hi3c->Init.CtrlBusCharacteristic.BusFreeDuration = 0x28;",
                          "p_hi3c->Init.CtrlBusCharacteristic.BusFreeDuration = 0x33; /* Mixed bus tBUF. */")
    return '#include "d1.h"\n' + source + """
int d1_set_sdr_timing(uint8_t id) {
    return _set_i3c_scl_freq(vl53l9_get_device(id)->bus, I3C_SCL_FREQ_12_5MHZ);
}
"""


def msp_source():
    source = MAIN.with_name("stm32n6xx_hal_msp.c").read_text()
    source = replace_once(source, "__HAL_RCC_GPIOB_CLK_ENABLE();\n    /**I3C2 GPIO Configuration",
                          "__HAL_RCC_GPIOH_CLK_ENABLE();\n    /**I3C2 GPIO Configuration")
    source = replace_once(source, "GPIO_InitStruct.Pin = GPIO_PIN_11|GPIO_PIN_10;",
                          "GPIO_InitStruct.Pin = GPIO_PIN_8|GPIO_PIN_7;")
    source = replace_once(source, "GPIO_InitStruct.Alternate = GPIO_AF2_I3C2;\n    HAL_GPIO_Init(GPIOB,",
                          "GPIO_InitStruct.Alternate = GPIO_AF2_I3C2;\n    HAL_GPIO_Init(GPIOH,")
    source = replace_once(source, "HAL_GPIO_DeInit(GPIOB, GPIO_PIN_11|GPIO_PIN_10);",
                          "HAL_GPIO_DeInit(GPIOH, GPIO_PIN_8|GPIO_PIN_7);")
    source = source.replace("PB11     ------> I3C2_SDA", "PH8      ------> I3C2_SDA")
    source = source.replace("PB10     ------> I3C2_SCL", "PH7      ------> I3C2_SCL")
    for channel in (0, 2):
        source = replace_once(source, f"handle_GPDMA1_Channel{channel}.Init.Direction = DMA_PERIPH_TO_MEMORY;",
                              f"handle_GPDMA1_Channel{channel}.Init.Direction = DMA_MEMORY_TO_PERIPH;")
    return source


def transport_source():
    source = TRANSPORT.read_text()
    source = replace_once(source, "    uint8_t *rx_buffer;", "    const void *rx_owner;\n    uint8_t *rx_buffer;")
    source = replace_once(source, "    /* Transfer the entire exclusive allocation",
                          """    if (storage->rx_prepared) {
        _i3c_release_call(storage);
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    storage->rx_owner = p_dev;
    /* Transfer the entire exclusive allocation""")
    source = replace_once(source, "    if (storage->rx_pending || (storage->rx_prepared && !completed)) {",
                          """    if (storage->rx_owner != p_dev) {
        _i3c_release_call(storage);
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    if (storage->rx_pending || (storage->rx_prepared && !completed)) {""")
    source = replace_once(source, "        storage->rx_buffer = NULL;", "        storage->rx_owner = NULL;\n        storage->rx_buffer = NULL;")
    source = replace_once(source, "        if (!storage->rx_prepared || (uint8_t *)p_values != storage->rx_buffer || size > storage->rx_capacity) {",
                          """        if (!storage->rx_prepared || storage->rx_owner != p_dev ||
            (uint8_t *)p_values != storage->rx_buffer || size > storage->rx_capacity) {""")
    # Polling Tx returns its final state/status. D1 must not spin after a HAL
    # error because that would prevent failure containment from holding XSHUT.
    spin = """        while ((HAL_I3C_GetState(p_hi3c) != HAL_I3C_STATE_READY) &&
               (HAL_I3C_GetState(p_hi3c) != HAL_I3C_STATE_LISTEN)) {
        }
"""
    if source.count(spin) != 2:
        raise ValueError("D1 polling Tx postcondition anchors changed")
    return source.replace(spin, "")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dual-i3c", action="store_true")
    parser.add_argument("kind", choices=("main", "event", "transport", "msp"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    source = main_source(args.dual_i3c) if args.kind == "main" else globals()[f"{args.kind}_source"]()
    args.output.write_text(source)


if __name__ == "__main__":
    main()
