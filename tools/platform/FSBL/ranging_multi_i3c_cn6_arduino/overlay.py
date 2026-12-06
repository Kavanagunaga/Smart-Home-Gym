#!/usr/bin/env python3
"""Apply CN6 and Arduino integration changes to build-local STM32 and ST example sources."""

import argparse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CORE = ROOT / "platform/FSBL/Core/Src"


def replace(source, before, after):
    if source.count(before) != 1:
        raise ValueError(f"Expected one source anchor: {before!r}")
    return source.replace(before, after, 1)


def replace_section(source, first, last, body):
    begin = source.index(first)
    end = source.index(last, begin)
    return replace(source, source[begin:end], body)


def main_source(i3c2_route="cn6"):
    source = (CORE / "main.c").read_text()
    source = replace(source, '#include "main.h"', '#include "main.h"\n#include "dual_ranging.h"')
    source = replace(
        source,
        """  if (HAL_TIM_PWM_Start(&htim14, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }""",
        """  dual_require(DUAL_ARDUINO, "arduino_pwm_start", HAL_TIM_PWM_Start(&htim14, TIM_CHANNEL_1));
  dual_start_camera_clock();""",
    )
    if i3c2_route == "cn6":
        return source

    source = replace(source, '#include "dual_ranging.h"',
                     '#include "dual_ranging.h"\n#include "dual_cn2.h"')
    source = replace(source, "  dual_start_camera_clock();",
                     "  dual_start_camera_clock();\n  dual_cn2_boot();")
    source = replace(source, "  if (HAL_I3C_Init(&hi3c2) != HAL_OK)",
                     "  dual_cn2_set_timing(&hi3c2, false);\n  if (HAL_I3C_Init(&hi3c2) != HAL_OK)")
    source = replace(source, "  __HAL_RCC_GPIOA_CLK_ENABLE();\n",
                     "  __HAL_RCC_GPIOA_CLK_ENABLE();\n"
                     "  /* Restore the U8B output net to analog mode on a RAM reload. */\n"
                     "  HAL_GPIO_DeInit(GPIOA, GPIO_PIN_12);\n")
    for old, new in (
        ("GPIOA,GPIO_PIN_12", "SYNC_ARD_GPIO_Port,SYNC_ARD_Pin"),
        ("GPIOB,GPIO_PIN_10", "GPIOH,GPIO_PIN_7"),
        ("GPIOB,GPIO_PIN_11", "GPIOH,GPIO_PIN_8"),
        ("GPIOB,GPIO_PIN_13", "INTR_CAM_GPIO_Port,INTR_CAM_Pin"),
        ("GPIOG,GPIO_PIN_9", "SYNC_CAM_GPIO_Port,SYNC_CAM_Pin"),
        ("GPIOO,GPIO_PIN_5", "XSHUT_CAM_GPIO_Port,XSHUT_CAM_Pin"),
    ):
        source = replace(source, old + ",GPIO_PIN_SEC", new + ",GPIO_PIN_SEC")
    source = replace(source, "HAL_EXTI_ConfigLineAttributes(EXTI_LINE_13, EXTI_LINE_SEC);",
                     "HAL_EXTI_ConfigLineAttributes(EXTI_LINE_0, EXTI_LINE_SEC);")
    source = replace(source, """  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(INTR_CAM_GPIO_Port, &GPIO_InitStruct);""",
                     """  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(INTR_CAM_GPIO_Port, &GPIO_InitStruct);""")
    return replace(source, "  HAL_NVIC_SetPriority(INTR_CAM_EXTI_IRQn, 0, 0);",
                   "  NVIC_ClearTargetState(INTR_CAM_EXTI_IRQn);\n"
                   "  HAL_NVIC_SetPriority(INTR_CAM_EXTI_IRQn, 0, 0);")


def msp_source(i3c2_route="cn6"):
    source = (CORE / "stm32n6xx_hal_msp.c").read_text()
    # TX and control are memory-to-peripheral. RX stays peripheral-to-memory.
    for channel in (0, 2):
        source = replace(source,
                         f"handle_GPDMA1_Channel{channel}.Init.Direction = DMA_PERIPH_TO_MEMORY;",
                         f"handle_GPDMA1_Channel{channel}.Init.Direction = DMA_MEMORY_TO_PERIPH;")
    if i3c2_route == "cn6":
        return source

    source = replace_section(source, "    __HAL_RCC_GPIOB_CLK_ENABLE();\n    /**I3C2 GPIO Configuration",
                             "    /* I3C2 DMA Init */", """    const uint32_t gpio_b_enabled = __HAL_RCC_GPIOB_IS_CLK_ENABLED();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_10 | GPIO_PIN_11);
    if (!gpio_b_enabled) {
      __HAL_RCC_GPIOB_CLK_DISABLE();
    }
    __HAL_RCC_GPIOH_CLK_ENABLE();

    /* Morpho CN2: PH7 SCL, PH8 SDA. External pull-ups are fitted at CN2. */
    GPIO_InitStruct.Pin = GPIO_PIN_7 | GPIO_PIN_8;
    GPIO_InitStruct.Mode = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull = GPIO_NOPULL;
    GPIO_InitStruct.Speed = CN2_GPIO_SPEED;
    GPIO_InitStruct.Alternate = GPIO_AF2_I3C2;
    HAL_GPIO_Init(GPIOH, &GPIO_InitStruct);

""")
    return replace(source, """    /**I3C2 GPIO Configuration
    PB11     ------> I3C2_SDA
    PB10     ------> I3C2_SCL
    */
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_11|GPIO_PIN_10);""",
                   "    HAL_GPIO_DeInit(GPIOH, GPIO_PIN_7 | GPIO_PIN_8);")


def event_source(i3c2_route="cn6"):
    source = (ROOT / "interface/platform/platform_utils.c").read_text()
    source = '#include "dual_ranging.h"\n' + source
    source = replace(source, "void HAL_GPIO_EXTI_Falling_Callback(uint16_t GPIO_Pin) {",
                     "void HAL_GPIO_EXTI_Falling_Callback(uint16_t GPIO_Pin) {\n    dual_frame_irq(GPIO_Pin);")
    source = replace_section(source, "int platform_assign_dynamic_address(void)",
                             "int platform_ctrl_gpio", """int platform_assign_dynamic_address(void)
{
    g_i3c_daa_count = 0;

    /* Keep the factory platform's bus order, with one default-address target on each bus. */
    for (unsigned index = 0; g_i3c_handles[index] != NULL; ++index) {
        I3C_HandleTypeDef *bus = g_i3c_handles[index];
        uint8_t id = bus == &hi3c1 ? DUAL_ARDUINO : DUAL_CAMERA;
        vl53l9_device_t *dev = vl53l9_get_device(id);
        dual_require(id, "daa_route", dev && dev->bus == bus ? 0 : VL53L9_ERROR_INVALID_STATE);

        i3c_instance_t instance = _get_i3c_instance(bus);
        g_i3c_daa_evt[instance] = false;
        dual_require(id, "daa_timing_1MHz", _set_i3c_scl_freq(bus, I3C_SCL_FREQ_1MHZ));

        uint32_t daa_option = I3C_RSTDAA_THEN_ENTDAA;
        const char *daa_stage = "daa_rstdaa_entdaa";
#ifdef CN2_DAA_ONLY_ENTDAA
        if (bus == &hi3c2) {
            daa_option = I3C_ONLY_ENTDAA;
            daa_stage = "daa_only_entdaa";
        }
#endif
        uint64_t payload = 0;
        HAL_StatusTypeDef hal = HAL_I3C_Ctrl_DynAddrAssign(bus, &payload, daa_option, 5000);
        if (hal != HAL_BUSY || bus->ErrorCode || bus->State != HAL_I3C_STATE_BUSY_DAA) {
            dual_require(id, daa_stage, hal == HAL_OK ? VL53L9_ERROR_INVALID_STATE : (int)hal);
        }

        I3C_ENTDAAPayloadTypeDef info = {0};
        dual_require(id, "daa_decode_pid", HAL_I3C_Get_ENTDAA_Payload_Info(bus, payload, &info));
        dual_require(id, "daa_instance", info.PID.MIPIID == dev->instance_id && payload != 0U ? 0 :
                     VL53L9_ERROR_INVALID_STATE);

        dual_require(id, "daa_set_address", HAL_I3C_Ctrl_SetDynAddr(bus, dev->address));
        HAL_Delay(1);
        uint64_t next_payload = 0;
        /* The HAL continues the in-flight ENTDAA at BUSY_DAA and skips RSTDAA. */
        hal = HAL_I3C_Ctrl_DynAddrAssign(bus, &next_payload, daa_option, 5000);
        if (hal != HAL_OK || bus->ErrorCode || bus->State != HAL_I3C_STATE_READY) {
            dual_require(id, "daa_complete", hal == HAL_OK ? VL53L9_ERROR_INVALID_STATE : (int)hal);
        }
        g_i3c_daa_payload[g_i3c_daa_count++] = payload;
        g_i3c_daa_evt[instance] = true;

        dual_require(id, "i3c_timing_12_5MHz", _set_i3c_scl_freq(bus, I3C_SCL_FREQ_12_5MHZ));
        printf("[DUAL DAA] id=%u bus=I3C%u addr=0x%02X instance=%lu\\n",
               id, index + 1U, dev->address, (unsigned long)info.PID.MIPIID);
    }

    dual_require(DUAL_BOARD, "daa_count", g_i3c_daa_count == NB_DEVICES ? 0 : VL53L9_ERROR_INVALID_STATE);
    return 0;
}

""")
    for step, call in (("deinit", "HAL_I3C_DeInit(p_hi3c)"), ("init", "HAL_I3C_Init(p_hi3c)")):
        source = replace(source, f"    if ({call} != HAL_OK) {{\n        return -1;\n    }}",
                         f"    HAL_StatusTypeDef {step}_rc = {call};\n"
                         f"    if ({step}_rc != HAL_OK) {{\n        return {step}_rc;\n    }}")
    if i3c2_route == "cn6":
        return source

    source = '#include "dual_cn2.h"\n' + source
    source = replace(source, '"daa_timing_1MHz"', '"daa_timing"')
    source = replace(source, '''        dual_require(id, "i3c_timing_12_5MHz",''',
                     '''        dual_daa_report();
        dual_require(id, "i3c_sdr_timing",''')
    source = replace(source, "    HAL_StatusTypeDef init_rc = HAL_I3C_Init(p_hi3c);",
                     """    if (p_hi3c == &hi3c2) {
        dual_cn2_set_timing(p_hi3c, freq == I3C_SCL_FREQ_12_5MHZ);
    }
    HAL_StatusTypeDef init_rc = HAL_I3C_Init(p_hi3c);""")
    return replace(source, '''        printf("[DUAL DAA] id=%u bus=I3C%u addr=0x%02X instance=%lu\\n",
               id, index + 1U, dev->address, (unsigned long)info.PID.MIPIID);''',
                   '''        printf("[DUAL DAA] id=%u bus=I3C%u addr=0x%02X instance=%lu TIMINGR0=0x%08lX TIMINGR1=0x%08lX\\n",
               id, index + 1U, dev->address, (unsigned long)info.PID.MIPIID,
               (unsigned long)bus->Instance->TIMINGR0, (unsigned long)bus->Instance->TIMINGR1);''')


def app_source(i3c2_route="cn6"):
    source = (ROOT / "app/ranging_multi_i3c/vl53l9_app.c").read_text()
    source = source[:source.index("\nint _update_device_address(void) {")]
    source = replace(source, "#include <stdint.h>", '#include <stdint.h>\n#include "dual_ranging.h"')
    source = replace_section(source, "#if (NB_DEVICES < 2)", "void vl53l9_app()", """#if NB_DEVICES != 2 || CONF_SHARED_I3C_BUS
#error "This target requires the two factory device entries on separate controllers"
#endif

""")
    source = replace(source, "    int ret;\n", "")
    source = replace(source, "    vl53l9_get_raw_buffer_size(p_profile->binning, p_profile->dss, &raw_buffer_size);",
                     """    dual_require(DUAL_BOARD, "profile_lookup", p_profile ? 0 : VL53L9_ERROR_INVALID_PARAM);
    dual_require(DUAL_BOARD, "raw_buffer_size",
                 vl53l9_get_raw_buffer_size(p_profile->binning, p_profile->dss, &raw_buffer_size));""")
    source = replace(source, "    vl53l9_utils_get_i3c_resolution(p_profile->binning, p_profile->dss, &in_width, &in_height);",
                     """    dual_require(DUAL_BOARD, "raw_geometry",
                 vl53l9_utils_get_i3c_resolution(p_profile->binning, p_profile->dss, &in_width, &in_height));""")
    source = replace(source, "    vl53l9_utils_get_frame_resolution(p_profile->binning, &out_width, &out_height);",
                     """    dual_require(DUAL_BOARD, "depth_geometry",
                 vl53l9_utils_get_frame_resolution(p_profile->binning, &out_width, &out_height));""")
    source = replace_section(source, "    /* perform sensor and bus reset */",
                             "    /* initialize sensor and retrieve calibration data */", """    puts("[DUAL BOOT] id=0 B CN6 I3C2, id=1 A Arduino I3C1, separate default addresses");
    for (i = 0; i < NB_DEVICES; i++) {
        dual_require(i, "reset", platform_power_reset(i));
    }
    dual_require(DUAL_BOARD, "daa", platform_assign_dynamic_address());

""")
    if i3c2_route == "cn2":
        source = replace(source, "id=0 B CN6 I3C2", "id=0 B CN2 I3C2")

    for operation, call in (
        ("sensor_init", "vl53l9_init(p_dev)"),
        ("calibration", "vl53l9_get_calib_data(p_dev, calib_data[i])"),
        ("manual_sync", "vl53l9_set_sync_mode(p_dev, VL53L9_SYNC_MANUAL)"),
        ("start", "vl53l9_start(p_dev)"),
        ("transform_initialize", "transform_initialize(p_transform[i])"),
        ("transform_raw_caps", 'transform_set_stream_capabilities(p_transform[i], "raw", raw_caps)'),
        ("transform_depth_caps", 'transform_set_stream_capabilities(p_transform[i], "depth", depth_caps)'),
        ("transform_calibration", 'transform_set_control(p_transform[i], "calib-buffer",\n'
         '                                    (value_t){ .val.v_ptr = calib_data[i], .tid = VTID_POINTER })'),
        ("transform_prepare", "transform_prepare(p_transform[i])"),
    ):
        source = replace(source, f"        ret = {call};\n        if (ret) {{\n"
                                 "            vl53l9_app_handle_error();\n        }",
                         f'        dual_require(i, "{operation}", {call});')
    source = replace(source, "        vl53l9_utils_set_profile(p_dev, p_profile);",
                     '        dual_require(i, "profile", vl53l9_utils_set_profile(p_dev, p_profile));')
    source = replace(source, "        platform_acknowledge_event(i, PLATFORM_GPIO_IT_EVT);",
                     '        dual_require(i, "clear_start_irq", platform_acknowledge_event(i, PLATFORM_GPIO_IT_EVT));')
    source = replace(source, "        p_transform[i] = vl53l9_transform_create();",
                     """        p_transform[i] = vl53l9_transform_create();
        dual_require(i, "transform_allocate", p_transform[i] ? 0 : VL53L9_ERROR_INTERNAL);""")
    source = replace(source, "        stream_buffers[i] = stream_buffers_new(2);",
                     """        stream_buffers[i] = stream_buffers_new(2);
        dual_require(i, "stream_allocate", stream_buffers[i] ? 0 : VL53L9_ERROR_INTERNAL);""")
    source = replace(source, "        stream_buffers_add(stream_buffers[i], &depth_temp);",
                     "        stream_buffers_add(stream_buffers[i], &depth_temp);\n        dual_log_ready(i);")

    source = replace_section(source, "    uint32_t start_time[NB_DEVICES]", "    while (1) {", """    dual_begin_stream();
    dual_trigger(current_sensor, p_profile->frame_period_us);

""")
    source = replace(source, "        vl53l9_device_t *p_dev_next = vl53l9_get_device(next_sensor);\n", "")
    source = replace_section(source, "        /* poll frame ready */", "        /* process previous frame", """        dual_wait_frame_ready(current_sensor);
        dual_require(current_sensor, "ack_frame_irq",
                     platform_acknowledge_event(current_sensor, PLATFORM_GPIO_IT_EVT));

        /* Preserve ST's alternating trigger and background readout order. */
        dual_trigger(next_sensor, p_profile->frame_period_us);

        const memory_t *raw_memory = memories_get(in_raw_buf[current_sensor].memories, 0);
        dual_require(current_sensor, "raw_allocation", raw_memory && raw_memory->offset == 0U &&
                     raw_memory->maxsize <= UINT32_MAX ? 0 : VL53L9_ERROR_INVALID_PARAM);
        dual_require(current_sensor, "clear_dma_event",
                     platform_acknowledge_event(current_sensor, PLATFORM_I3C_DMA_RX_EVT));
        dual_require(current_sensor, "prepare_dma",
                     platform_i3c_dma_rx_prepare(p_dev_current, p_raw_data_current, (uint32_t)raw_memory->maxsize));
        dual_require(current_sensor, "start_frame_dma",
                     vl53l9_get_frame_async(p_dev_current, p_raw_data_current, raw_buffer_size));

""")
    source = replace_section(source, '            ret = transform_process_stream', "            frame_ready_to_process[prev_sensor] = false;", """            dual_require(prev_sensor, "process_depth",
                         transform_process_stream(p_transform[prev_sensor], stream_buffers[prev_sensor]));
            dual_record_processed(prev_sensor, (const float *)buffer_get_data(&out_depth_buf[prev_sensor], 0),
                                  out_width, out_height);

""")
    source = replace_section(source, "        ret = platform_wait_for_event(current_sensor, PLATFORM_I3C_DMA_RX_EVT",
                           "        /* update sensor indices", """        dual_require(current_sensor, "wait_frame_dma",
                     platform_wait_for_event(current_sensor, PLATFORM_I3C_DMA_RX_EVT, 1000));
        dual_require(current_sensor, "ack_dma_event",
                     platform_acknowledge_event(current_sensor, PLATFORM_I3C_DMA_RX_EVT));
        dual_require(current_sensor, "finish_dma", platform_i3c_dma_rx_finish(p_dev_current, true));
        dual_require(current_sensor, "ack_sensor_frame",
                     vl53l9_get_frame_async_ack(p_dev_current, p_raw_data_current, raw_buffer_size));
        dual_retire_frame(current_sensor, p_raw_data_current, raw_buffer_size, out_width, out_height,
                          p_profile->binning, p_profile->dss);
        frame_ready_to_process[current_sensor] = true;
        dual_report_frames();

""")
    if i3c2_route == "cn6":
        return source

    source = replace(source, '#include "dual_ranging.h"',
                     '#include "dual_ranging.h"\n#ifdef CN2_DAA_ONLY_ENTDAA\n#include "dual_cn2.h"\n#endif\n'
                     '#ifdef CN2_LDD_DIAG\n#include "dual_cn2_ldd_diag.h"\n#endif')
    source = replace(source, '        dual_require(i, "start", vl53l9_start(p_dev));',
                     '''#ifdef CN2_LDD_DIAG
        dual_ldd_profile(i);
        dual_ldd_boundary(i, "before_start", 0);
        int start_rc = vl53l9_start(p_dev);
        dual_ldd_boundary(i, "after_start", start_rc);
        dual_require(i, "start", start_rc);
#else
        dual_require(i, "start", vl53l9_start(p_dev));
#endif''')
    source = replace(source, """        dual_require(current_sensor, "start_frame_dma",
                     vl53l9_get_frame_async(p_dev_current, p_raw_data_current, raw_buffer_size));""",
                     """#ifdef CN2_POLL_FRAME_READY
        if (current_sensor == DUAL_CAMERA) {
#ifdef CN2_LDD_DIAG
            dual_ldd_boundary(current_sensor, "before_ready", 0);
            int ready_rc = dual_cn2_poll_frame_ready(p_dev_current);
            dual_ldd_boundary(current_sensor, "after_ready", ready_rc);
            dual_require(current_sensor, "poll_frame_ready", ready_rc);
#else
            dual_require(current_sensor, "poll_frame_ready", dual_cn2_poll_frame_ready(p_dev_current));
#endif
        }
#endif
#ifdef CN2_LDD_DIAG
        dual_ldd_boundary(current_sensor, "before_dma", 0);
#endif
#if defined(CN2_DAA_ONLY_ENTDAA) && !defined(CN2_POLL_FRAME_READY)
        unsigned frame_retries = 0U;
        int frame_rc = current_sensor == DUAL_CAMERA
            ? dual_cn2_start_frame_dma(p_dev_current, p_raw_data_current, raw_buffer_size, &frame_retries)
            : vl53l9_get_frame_async(p_dev_current, p_raw_data_current, raw_buffer_size);
        dual_require(current_sensor, "start_frame_dma", frame_rc);
#else
        dual_require(current_sensor, "start_frame_dma",
                     vl53l9_get_frame_async(p_dev_current, p_raw_data_current, raw_buffer_size));
#endif""")
    source = replace(source, """        dual_require(current_sensor, "ack_sensor_frame",
                     vl53l9_get_frame_async_ack(p_dev_current, p_raw_data_current, raw_buffer_size));""",
                     """#ifdef CN2_LDD_DIAG
        dual_ldd_boundary(current_sensor, "after_dma_before_ack", 0);
        int ack_rc = vl53l9_get_frame_async_ack(p_dev_current, p_raw_data_current, raw_buffer_size);
        dual_ldd_boundary(current_sensor, "after_ack", ack_rc);
        dual_require(current_sensor, "ack_sensor_frame", ack_rc);
#else
        dual_require(current_sensor, "ack_sensor_frame",
                     vl53l9_get_frame_async_ack(p_dev_current, p_raw_data_current, raw_buffer_size));
#endif""")
    return replace(source, '        frame_ready_to_process[current_sensor] = true;\n        dual_report_frames();',
                   """#if defined(CN2_DAA_ONLY_ENTDAA) && !defined(CN2_POLL_FRAME_READY)
        if (frame_retries != 0U) {
            printf("[DUAL FRAME RETRY] id=%u retries=%u\\n", current_sensor, frame_retries);
        }
#endif
        frame_ready_to_process[current_sensor] = true;
        dual_report_frames();""")


def hal_source(i3c2_route="cn2"):
    if i3c2_route != "cn2":
        raise ValueError("The instrumented I3C HAL is only used for the CN2 build")

    path = ROOT / "platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_i3c.c"
    source = replace(path.read_text(), '#include "stm32n6xx_hal.h"',
                     '#include "stm32n6xx_hal.h"\n#include "dual_cn2.h"')

    # Capture raw flags before the HAL clears them inside either blocking wait.
    for name in ("I3C_WaitOnFlagUntilTimeout", "I3C_WaitOnDAAUntilTimeout"):
        start = source.rindex("static HAL_StatusTypeDef " + name + "(")
        end = source.index("\n}\n", start)
        wait = source[start:end]
        source = replace(source, wait, replace(wait, "      LL_I3C_ClearFlag_ERR(hi3c->Instance);",
                                                "      dual_daa_snapshot(hi3c);\n"
                                                "      LL_I3C_ClearFlag_ERR(hi3c->Instance);"))

    start = source.index("HAL_StatusTypeDef HAL_I3C_Ctrl_DynAddrAssign(")
    end = source.index("\n}\n", start)
    daa = source[start:end]
    instrumented = replace(daa, "        LL_I3C_ControllerHandleCCC(hi3c->Instance, I3C_BROADCAST_RSTDAA,",
                           "        dual_daa_begin(hi3c, I3C_BROADCAST_RSTDAA);\n"
                           "        LL_I3C_ControllerHandleCCC(hi3c->Instance, I3C_BROADCAST_RSTDAA,")
    instrumented = replace(instrumented,
                           "        status = I3C_WaitOnFlagUntilTimeout(hi3c, HAL_I3C_FLAG_FCF, RESET, timeout, tickstart);",
                           "        status = I3C_WaitOnFlagUntilTimeout(hi3c, HAL_I3C_FLAG_FCF, RESET, timeout, tickstart);\n"
                           "        dual_daa_snapshot(hi3c);")
    instrumented = replace(instrumented, "        I3C_StateUpdate(hi3c);\n      }",
                           "        I3C_StateUpdate(hi3c);\n"
                           "        dual_daa_end(hi3c, status, 0U);\n      }")
    instrumented = replace(instrumented, "          /* Check on the state */",
                           "          dual_daa_begin(hi3c, I3C_BROADCAST_ENTDAA);\n"
                           "          /* Check on the state */")
    instrumented = replace(instrumented,
                           "          status = I3C_WaitOnDAAUntilTimeout(hi3c, timeout, tickstart);",
                           "          status = I3C_WaitOnDAAUntilTimeout(hi3c, timeout, tickstart);\n"
                           "          dual_daa_snapshot(hi3c);")
    instrumented = replace(instrumented, "            I3C_StateUpdate(hi3c);\n          }",
                           "            I3C_StateUpdate(hi3c);\n          }\n"
                           "          dual_daa_end(hi3c, status, *target_payload);")
    return source[:start] + instrumented + source[end:]


def main():
    generators = {"main": main_source, "msp": msp_source, "event": event_source,
                  "app": app_source, "hal_i3c": hal_source}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=generators)
    parser.add_argument("output", type=Path)
    parser.add_argument("--i3c2-route", choices=("cn6", "cn2"), default="cn6")
    args = parser.parse_args()
    source = generators[args.kind](args.i3c2_route)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(source)


if __name__ == "__main__":
    main()
