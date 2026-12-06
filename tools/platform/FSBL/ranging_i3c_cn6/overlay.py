#!/usr/bin/env python3
"""Keep the factory camera route and timing in a separate I3C ranging image."""

import argparse
from pathlib import Path
import runpy

ROOT = Path(__file__).resolve().parents[3]
CORE = ROOT / "platform/FSBL/Core/Src"
DUAL = runpy.run_path(str(Path(__file__).resolve().parent.parent / "ranging_multi_i3c_cn6_arduino/overlay.py"))
replace = DUAL["replace"]
replace_section = DUAL["replace_section"]


def camera_clock_pins(source):
    return (source.replace("TIM14", "TIM2").replace("htim14", "htim2")
            .replace("AP_CLK_GPIO_Port", "GPIOA").replace("AP_CLK_Pin", "GPIO_PIN_0"))


def main_source():
    source = camera_clock_pins((CORE / "main.c").read_text())
    source = replace(source, """  /* SYSCLK 400 MHz / 2 = 200 MHz timer kernel clock. */
  PeriphClkInitStruct.TIMPresSelection = RCC_TIMPRES_DIV2;""",
                     """  /* Factory CN6 uses a 400 MHz timer kernel. */
  PeriphClkInitStruct.TIMPresSelection = RCC_TIMPRES_DIV1;""")
    source = replace(source, "  /* 200 MHz / (15 + 1) = 12.5 MHz on Arduino D11 (PG2). */",
                     "  /* 400 MHz / (31 + 1) = 12.5 MHz on CN6 PA0. */")
    source = replace(source, "htim2.Init.Period = 15;", "htim2.Init.Period = 31;")
    source = replace(source, "sConfigOC.Pulse = 8;", "sConfigOC.Pulse = 16;")
    source = replace(source, "sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;", "sConfigOC.OCFastMode = TIM_OCFAST_ENABLE;")
    source = replace(source, "  TIM_OC_InitTypeDef sConfigOC = {0};",
                     "  TIM_MasterConfigTypeDef sMasterConfig = {0};\n  TIM_OC_InitTypeDef sConfigOC = {0};")
    return replace(source, "  sConfigOC.OCMode = TIM_OCMODE_PWM1;", """  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;""")


def msp_source():
    source = camera_clock_pins(DUAL["msp_source"]())
    source = replace(source, """    __HAL_RCC_TIM2_FORCE_RESET();
    __HAL_RCC_TIM2_RELEASE_RESET();
""", "")
    source = replace(source, """    __HAL_RCC_GPIOG_CLK_ENABLE();
    /**TIM2 GPIO Configuration
    PG2     ------> TIM2_CH1 (Arduino D11)""",
                     """    __HAL_RCC_GPIOA_CLK_ENABLE();
    /**TIM2 GPIO Configuration
    PA0     ------> TIM2_CH1 (CN6)""")
    return replace(source, "GPIO_AF11_TIM2", "GPIO_AF1_TIM2")


def event_source():
    source = (ROOT / "interface/platform/platform_utils.c").read_text()
    source = ('#include "cn6_test.h"\n' + source.replace("GPIOD", "INTR_CAM_GPIO_Port")
              .replace("GPIO_PIN_9", "INTR_CAM_Pin").replace("EXTI9_IRQn", "INTR_CAM_EXTI_IRQn")
              .replace("pd9", "pb13").replace("PD9", "PB13"))
    return replace_section(source, "int platform_assign_dynamic_address(void)", "int platform_ctrl_gpio",
                           """int platform_assign_dynamic_address(void)
{
    vl53l9_device_t *dev = vl53l9_get_device(0);
    I3C_HandleTypeDef *bus = dev->bus;
    cn6_result.stage = "route";
    if (bus != &hi3c2 || bus->Instance != I3C2) return VL53L9_ERROR_INVALID_STATE;
    g_i3c_daa_count = 0;
    g_i3c_daa_evt[I3C_INSTANCE_2] = false;

    cn6_result.stage = "timing_1MHz";
    int rc = _set_i3c_scl_freq(bus, I3C_SCL_FREQ_1MHZ);
    if (rc) return rc;
    cn6_result.timingr0 = bus->Instance->TIMINGR0;
    cn6_result.timingr1 = bus->Instance->TIMINGR1;

    cn6_result.stage = "initial_assignment";
    uint64_t payload = 0;
    HAL_StatusTypeDef hal = HAL_I3C_Ctrl_DynAddrAssign(bus, &payload, I3C_RSTDAA_THEN_ENTDAA, 5000);
    cn6_result.initial_hal_rc = hal;
    if (hal != HAL_BUSY || bus->ErrorCode || cn6_result.first_failed_ccc)
        return hal == HAL_TIMEOUT ? VL53L9_ERROR_TIMEOUT : VL53L9_ERROR_INVALID_OPERATION;

    cn6_result.stage = "pid";
    I3C_ENTDAAPayloadTypeDef info = {0};
    hal = HAL_I3C_Get_ENTDAA_Payload_Info(bus, payload, &info);
    if (hal != HAL_OK || payload == 0U || info.PID.MIPIID != dev->instance_id)
        return VL53L9_ERROR_INVALID_STATE;

    cn6_result.stage = "assign_0x29";
    hal = HAL_I3C_Ctrl_SetDynAddr(bus, dev->address);
    if (hal != HAL_OK) return VL53L9_ERROR_INVALID_OPERATION;
    HAL_Delay(1);

    cn6_result.stage = "complete_entdaa";
    /* BUSY_DAA tells the factory HAL to continue ENTDAA without another RSTDAA. */
    uint64_t next_payload = 0;
    hal = HAL_I3C_Ctrl_DynAddrAssign(bus, &next_payload, I3C_RSTDAA_THEN_ENTDAA, 5000);
    cn6_result.finish_hal_rc = hal;
    if (hal != HAL_OK || bus->ErrorCode || cn6_result.first_failed_ccc)
        return hal == HAL_TIMEOUT ? VL53L9_ERROR_TIMEOUT : VL53L9_ERROR_INVALID_OPERATION;

    g_i3c_daa_payload[g_i3c_daa_count++] = payload;
    g_i3c_daa_evt[I3C_INSTANCE_2] = true;
    cn6_result.stage = "timing_12_5MHz";
    rc = _set_i3c_scl_freq(bus, I3C_SCL_FREQ_12_5MHZ);
    if (!rc) cn6_result.stage = "complete";
    return rc;
}

""")


def app_source():
    source = (ROOT / "app/ranging_i3c/vl53l9_app.c").read_text()
    source = '#include "cn6_test.h"\n' + source
    source = replace(source, "    /* Step 1: Reset sensor exactly once */",
                     """    if (cn6_startup(p_dev) != 0) {
        puts("[CN6 FAIL] unexpected controller, descriptor or AP_CLK");
        for (;;) __WFI();
    }

    /* Step 1: Reset sensor exactly once */""")
    source = replace(source, '    printf("[TOF] DAA rc = %d\\n", ret);',
                     '    cn6_daa_report(ret);')
    return replace(source, "            last_processed_frame_counter = captured_frame_counter;",
                   """            last_processed_frame_counter = captured_frame_counter;
            cn6_result.processed_frame = last_processed_frame_counter;
            ++cn6_result.processed_count;""")


def hal_source():
    path = ROOT / "platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_i3c.c"
    source = replace(path.read_text(), '#include "stm32n6xx_hal.h"',
                     '#include "stm32n6xx_hal.h"\n#include "cn6_test.h"')
    begin = source.index("HAL_StatusTypeDef HAL_I3C_Ctrl_DynAddrAssign(")
    end = source.index("\n}\n", begin)
    old = source[begin:end]
    new = replace(old, "        /* Update handle state parameter */\n        I3C_StateUpdate(hi3c);",
                  """        cn6_daa_phase(hi3c, I3C_BROADCAST_RSTDAA, status);
        /* Update handle state parameter */
        I3C_StateUpdate(hi3c);""")
    new = replace(new, "          status = I3C_WaitOnDAAUntilTimeout(hi3c, timeout, tickstart);",
                  """          status = I3C_WaitOnDAAUntilTimeout(hi3c, timeout, tickstart);
          cn6_daa_phase(hi3c, I3C_BROADCAST_ENTDAA, status);""")
    return source[:begin] + new + source[end:]


def main():
    generators = {"main": main_source, "msp": msp_source, "event": event_source,
                  "app": app_source, "hal_i3c": hal_source}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=generators)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = generators[args.kind]()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(source)


if __name__ == "__main__":
    main()
