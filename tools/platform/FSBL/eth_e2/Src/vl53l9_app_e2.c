/**
 ******************************************************************************
 * @file    vl53l9_app.c
 * @author  IMD Software Team
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2026 STMicroelectronics.
 * All rights reserved.
 *
 * This software is licensed under terms that can be found in the LICENSE file
 * in the root directory of this software component.
 * If no LICENSE file comes with this software, it is provided AS-IS.
 *
 ******************************************************************************
 */

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "media-c/stream_buffers.h"
#include "vl53l9.h"
#include "vl53l9_app_common.h"
#include "vl53l9_app_conf.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_interface.h"
#include "vl53l9_transform.h"
#include "eth_e2.h"
#include "vl53l9_utils.h"

#if defined(STM32N657xx)
#include "stm32n6xx.h" /* for SCB_InvalidateDCache_by_Addr */
#endif

#if (CONF_DISPLAY_FRAME == 1)
__attribute__((aligned(32))) __attribute__((
    section(".psram_section"))) volatile uint8_t g_lcd_layer_depth[CONF_LAYER_Y_MAX_SIZE * CONF_LAYER_X_MAX_SIZE];
#if (CONF_REFLECTANCE == 1)
__attribute__((aligned(32))) __attribute__((
    section(".psram_section"))) volatile uint8_t g_lcd_layer_refl[CONF_LAYER_Y_MAX_SIZE * CONF_LAYER_X_MAX_SIZE];
#endif
#endif

#if CONF_DEPTH_VALIDATION
static bool _depth_is_valid(float depth_mm) {
    /* _process_distance_check() uses 12000 mm for rejected ZF32 samples (replace-distance defaults to true).
     * Also exclude non-finite and non-positive measurements from this validation summary. */
    return isfinite(depth_mm) && depth_mm > 0.0f && depth_mm < 12000.0f;
}

static void _print_depth_validation(const float *depth, uint16_t width, uint16_t height, uint32_t frame_counter) {
    if (depth == NULL || width == 0 || height == 0) {
        printf("[DEPTH] frame=%lu unavailable\n", (unsigned long)frame_counter);
        return;
    }
    /* Zero-based center: choose the right/lower central pixel for even dimensions. */
    uint16_t cx = width / 2U, cy = height / 2U;
    uint16_t x0 = cx > 0U ? cx - 1U : 0U;
    uint16_t y0 = cy > 0U ? cy - 1U : 0U;
    uint16_t x1 = cx + 1U < width ? cx + 1U : width - 1U;
    uint16_t y1 = cy + 1U < height ? cy + 1U : height - 1U;
    float sum = 0.0f;
    unsigned int valid = 0;
    for (uint16_t y = y0; y <= y1; ++y) {
        for (uint16_t x = x0; x <= x1; ++x) {
            float sample = depth[(size_t)y * width + x];
            if (_depth_is_valid(sample)) {
                sum += sample;
                ++valid;
            }
        }
    }

    float center = depth[(size_t)cy * width + cx];
    bool center_valid = _depth_is_valid(center);
    char center_text[16] = "NA", mean_text[16] = "NA";
    /* Fixed-point decimal formatting avoids nano printf's optional floating-point support. */
    if (center_valid) {
        uint32_t tenths = (uint32_t)(center * 10.0f + 0.5f);
        snprintf(center_text, sizeof(center_text), "%lu.%lu", (unsigned long)(tenths / 10U),
                 (unsigned long)(tenths % 10U));
    }
    if (valid != 0U) {
        uint32_t tenths = (uint32_t)((sum / (float)valid) * 10.0f + 0.5f);
        snprintf(mean_text, sizeof(mean_text), "%lu.%lu", (unsigned long)(tenths / 10U),
                 (unsigned long)(tenths % 10U));
    }
    printf("[DEPTH] frame=%lu center=(%u,%u) center_mm=%s center_valid=%u roi_mean_mm=%s valid=%u/%u\n",
           (unsigned long)frame_counter, (unsigned int)cx, (unsigned int)cy, center_text,
           (unsigned int)center_valid, mean_text, valid, (unsigned int)((x1 - x0 + 1U) * (y1 - y0 + 1U)));
}
#endif /* CONF_DEPTH_VALIDATION */

void vl53l9_e2_capture(void) {

    int ret;
    transform_t *p_transform = vl53l9_transform_create();
    vl53l9_device_t *p_dev = vl53l9_get_device(CONF_DEVICE_ID);
    vl53l9_profile_t *p_profile = vl53l9_utils_get_profile(CONF_USECASE);

    uint16_t raw_buffer_size, frame_buffer_size; /* bytes */
    uint16_t in_width, in_height;                /* pixels */
    uint16_t out_width, out_height;              /* pixels */

    vl53l9_get_raw_buffer_size(p_profile->binning, p_profile->dss, &raw_buffer_size);
    vl53l9_utils_get_i3c_resolution(p_profile->binning, p_profile->dss, &in_width, &in_height);
    vl53l9_utils_get_frame_resolution(p_profile->binning, &out_width, &out_height);
    frame_buffer_size = out_width * out_height * sizeof(float);
    if (out_width != DEPTH_WIDTH || out_height != DEPTH_HEIGHT) {
        eth_e1_assert("E2 requires the unchanged 54x42 ZF32 profile");
    }

    /* Step 1: Reset sensor exactly once */
    printf("[TOF] Starting power reset\n");

    ret = platform_power_reset(CONF_DEVICE_ID);
    printf("[TOF] Power reset rc = %d\n", ret);

    if (ret != 0) {
        printf("[TOF ERROR] Power reset failed\n");
        vl53l9_app_handle_error();
    }

    /* Step 2: Assign I3C dynamic address exactly once */
    printf("[TOF] Starting I3C DAA\n");

    ret = platform_assign_dynamic_address();
    printf("[TOF] DAA rc = %d\n", ret);

    if (ret != 0) {
        printf("[TOF ERROR] No sensor assigned\n");
        while (1) {
            HAL_Delay(1000);
        }
    }

    /* Step 3: Initialize VL53L9CX */
    printf("[TOF] Starting sensor initialization\n");

    ret = vl53l9_init(p_dev);

    printf("[TOF] vl53l9_init returned: %d\n", ret);

    if (ret != 0) {
        printf("[TOF ERROR] Sensor initialization failed\n");
        vl53l9_app_handle_error();
    }

    /* Step 4: Retrieve calibration data */
    uint8_t calib_data[VL53L9_CALIB_DATA_SIZE];

    printf("[TOF] Reading calibration data\n");

    ret = vl53l9_get_calib_data(p_dev, calib_data);

    printf("[TOF] Calibration returned: %d\n", ret);

    if (ret != 0) {
        printf("[TOF ERROR] Calibration failed\n");
        vl53l9_app_handle_error();
    }

    vl53l9_utils_set_profile(p_dev, p_profile);

    /* initialize processing pipeline */
    ret = transform_initialize(p_transform);
    if (ret) {
        vl53l9_app_handle_error();
    }

    /* inspect available streams, capabilities and controls */
    const streams_t *stream_list;
    transform_get_streams(p_transform, &stream_list);
    streams_inspect(stream_list, printf);

    const controls_t *control_list;
    transform_get_controls(p_transform, &control_list);
    controls_inspect(control_list, printf);

    /**
     * NOTE:
     * setting capabilities is a mandatory step:
     *  - at least one input and one output stream must be set
     *  - input stream must be configured before output ones
     *  - there are no default capabilities, they must be explicitly set
     */

    /* build and set stream capabilities */
    const char *raw_pixel_format = (p_profile->dss == VL53L9_DSS_DISABLE) ? "3DMX" : "3DMD";
    capabilities_t *raw_caps = vl53l9_app_create_capabilities(in_width, in_height, raw_pixel_format);
    ret = transform_set_stream_capabilities(p_transform, "raw", raw_caps);
    if (ret) {
        vl53l9_app_handle_error();
    }
    vl53l9_app_free_capabilities(raw_caps);

    capabilities_t *depth_caps = vl53l9_app_create_capabilities(out_width, out_height, "ZF32");
    ret = transform_set_stream_capabilities(p_transform, "depth", depth_caps);
    if (ret) {
        vl53l9_app_handle_error();
    }
    vl53l9_app_free_capabilities(depth_caps);

#if CONF_REFLECTANCE
    capabilities_t *refl_caps = vl53l9_app_create_capabilities(out_width, out_height, "RF32");
    ret = transform_set_stream_capabilities(p_transform, "reflectance", refl_caps);
    if (ret) {
        vl53l9_app_handle_error();
    }
    vl53l9_app_free_capabilities(refl_caps);
#endif /* CONF_REFLECTANCE */

    /* set controls */

    /* NOTE: the following control is mandatory and must be set before calling prepare() */
    ret = transform_set_control(p_transform, "calib-buffer", (value_t){ .val.v_ptr = calib_data, .tid = VTID_POINTER });
    if (ret) {
        vl53l9_app_handle_error();
    }

    /* check pipeline configuration and compute internal parameters required for processing */
    ret = transform_prepare(p_transform);
    if (ret) {
        vl53l9_app_handle_error();
    }

    /* allocate buffer, raw input buffer is double buffered */
    uint8_t capture_index = 0;
    uint8_t process_index = 1;

    buffer_t in_raw_buffer[2] = { vl53l9_app_create_buffer(raw_buffer_size),
                                  vl53l9_app_create_buffer(raw_buffer_size) };

    /* build stream buffers */
    stream_buffer_t stream_items[] = {
        {
            .name = "raw",
            .buffer = in_raw_buffer[capture_index],
        },
        {
            .name = "depth",
            .buffer = vl53l9_app_create_buffer(frame_buffer_size),
        },
#if CONF_REFLECTANCE
        {
            .name = "reflectance",
            .buffer = vl53l9_app_create_buffer(frame_buffer_size),
        },
#endif /* CONF_REFLECTANCE */
    };

    stream_buffers_t stream_buffers = { .items = stream_items,
                                        .size = sizeof(stream_items) / sizeof(stream_buffer_t),
                                        .capacity = sizeof(stream_items) / sizeof(stream_buffer_t),
                                        .item_size = sizeof(stream_buffer_t) };

    ret = vl53l9_set_sync_mode(p_dev, VL53L9_SYNC_MANUAL);
    if (ret) {
        vl53l9_app_handle_error();
    }

    /* acknowledge to avoid stale interrupt event that may occur after reset */
    platform_acknowledge_event(CONF_DEVICE_ID, PLATFORM_GPIO_IT_EVT);

    ret = vl53l9_start(p_dev);
    if (ret) {
        vl53l9_app_handle_error();
    }

    platform_profiler_enable();
    uint32_t start_time = platform_profiler_get_timestamp();
    uint32_t stop_time;
    float frame_rate;

    bool is_first_frame = true;
    uint32_t captured_frame_counter = 0;
    uint32_t last_processed_frame_counter = 0; /* zero until the first frame is processed */
    uint64_t ready_timestamp_us[2] = {0};
    depth_tick_t frame_clock = {0};
#if CONF_DEPTH_VALIDATION
    uint32_t last_depth_print_ms = HAL_GetTick();
#endif

#if CONF_DISPLAY_FRAME
    /* configure display */
    platform_display_layer_config_t layer_config = { .x_size = out_width,
                                                     .y_size = out_height,
                                                     .x_margin = CONF_LAYER_X_MARGIN,
                                                     .y_margin = CONF_LAYER_Y_MARGIN,
                                                     .scaler = CONF_LAYER_SCALER * p_profile->binning,
                                                     .alpha = CONF_LAYER_ALPHA,
                                                     .frame_buffer = (uint32_t *)g_lcd_layer_depth };

    platform_display_enable();
    platform_display_configure_layer(&layer_config, LTDC_LAYER_1);
    platform_display_set_color_lut(LTDC_LAYER_1);

#if CONF_REFLECTANCE
    platform_display_layer_config_t refl_layer = layer_config;
    refl_layer.alpha = CONF_LAYER_ALPHA / 2;
    refl_layer.frame_buffer = (uint32_t *)g_lcd_layer_refl;
    ret = platform_display_configure_layer(&refl_layer, LTDC_LAYER_2);
    if (ret) {
        vl53l9_app_handle_error();
    }
#endif /* CONF_REFLECTANCE */
#endif /* CONF_DISPLAY_FRAME */

    while (1) {

        /* get pointer to the raw data buffer for the current capture index */
        uint8_t *p_raw_data = buffer_get_data(&in_raw_buffer[capture_index], 0);

        platform_stream_diag_begin(CONF_DEVICE_ID, captured_frame_counter, last_processed_frame_counter);
        ret = platform_arm_frame_ready(CONF_DEVICE_ID);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] platform_arm_frame_ready() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }
        ret = vl53l9_trigger_frame(p_dev);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] vl53l9_trigger_frame() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }

        ret = platform_wait_for_event(CONF_DEVICE_ID, PLATFORM_GPIO_IT_EVT, 1000);
        platform_stream_diag_wait_return(ret);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] platform_wait_for_event(PLATFORM_GPIO_IT_EVT) rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }

        /* Keep the observed frame-ready time with this raw-buffer index. */
        ready_timestamp_us[capture_index] = depth_tick_us(&frame_clock, HAL_GetTick());
        platform_acknowledge_event(CONF_DEVICE_ID, PLATFORM_GPIO_IT_EVT);

        /* The complete padded allocation is DMA-owned until finish, including DSS/status cache lines. */
        const memory_t *raw_memory = memories_get(in_raw_buffer[capture_index].memories, 0);
        ret = raw_memory != NULL && raw_memory->offset == 0U && raw_memory->maxsize <= UINT32_MAX
                  ? platform_i3c_dma_rx_prepare(p_dev, p_raw_data, (uint32_t)raw_memory->maxsize)
                  : VL53L9_ERROR_INVALID_PARAM;
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] platform_i3c_dma_rx_prepare() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }

        /* grab raw data from sensor and fill input buffer */
        ret = vl53l9_get_frame_async(p_dev, p_raw_data, raw_buffer_size);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] vl53l9_get_frame_async() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }

        /* process the previous frame while the sensor is acquiring the next one */
        if (!is_first_frame) {
            /* make stream buffer point to ready-to-process data while next frame is being acquired in capture buffer */
            stream_buffer_t *raw_stream = stream_buffers_find(&stream_buffers, "raw");
            raw_stream->buffer = in_raw_buffer[process_index];

            ret = transform_process_stream(p_transform, &stream_buffers);
            if (ret) {
                platform_stream_diag_dump();
                printf("[STREAM ERROR] transform_process_stream() rc=%d line=%d last_processed_frame=%lu\n",
                       ret, __LINE__, (unsigned long)last_processed_frame_counter);
                vl53l9_app_handle_error();
            }
            last_processed_frame_counter = captured_frame_counter;
            /* The completed depth belongs to process_index, not the in-flight capture. */
            stream_buffer_t *completed_depth = stream_buffers_find(&stream_buffers, "depth");
            const float *values = completed_depth != NULL
                                    ? (const float *)buffer_get_data(&completed_depth->buffer, 0) : NULL;
            if (!depth_snapshot_capture(&g_e2_snapshot, values, out_width, out_height,
                                        last_processed_frame_counter, ready_timestamp_us[process_index])) {
                eth_e1_assert("E2 snapshot dimensions/ownership invalid");
            }
        }

        ret = platform_wait_for_event(CONF_DEVICE_ID, PLATFORM_I3C_DMA_RX_EVT, 1000);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] platform_wait_for_event(PLATFORM_I3C_DMA_RX_EVT) rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }
        platform_acknowledge_event(CONF_DEVICE_ID, PLATFORM_I3C_DMA_RX_EVT);

        ret = platform_i3c_dma_rx_finish(p_dev, true);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] platform_i3c_dma_rx_finish() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }

        ret = vl53l9_get_frame_async_ack(p_dev, p_raw_data, raw_buffer_size);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] vl53l9_get_frame_async_ack() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }

        vl53l9_frame_t frame = { 0 };
        ret = vl53l9_utils_parse_frame(p_raw_data, raw_buffer_size, &frame);
        if (ret) {
            platform_stream_diag_dump();
            printf("[STREAM ERROR] vl53l9_utils_parse_frame() rc=%d line=%d last_processed_frame=%lu\n",
                   ret, __LINE__, (unsigned long)last_processed_frame_counter);
            vl53l9_app_handle_error();
        }
        captured_frame_counter = frame.p_metadata->frame_counter;

        /* First snapshot is complete. Current DMA has finished, cache ownership has
         * returned, its sensor ACK was checked and its metadata was parsed above.
         * Never trigger a third frame or service networking while ranging is active. */
        if (g_e2_snapshot.ready) {
            ret = vl53l9_stop(p_dev);
            printf("[E2 STOP] vl53l9_stop rc=%d drained_frame=%lu\n", ret,
                   (unsigned long)captured_frame_counter);
            if (ret != 0) {
                vl53l9_app_handle_error();
            }
            vl53l9_status_t stopped = {0};
            ret = vl53l9_get_status(p_dev, &stopped);
            printf("[E2 STOP] status_rc=%d fsm=%u command=%u\n", ret,
                   (unsigned)stopped.fsm, (unsigned)stopped.command);
            if (ret != 0 || stopped.fsm != 2U || stopped.command != 0U) {
                eth_e1_assert("E2 stop did not confirm STANDBY; Ethernet not started");
            }
            g_e2_sensor_stopped = true;
            _print_depth_validation(g_e2_snapshot.values, out_width, out_height, g_e2_snapshot.frame_id);
            printf("[E2 SNAPSHOT] frame=%lu timestamp_us=0x%08lX%08lX bytes=%u crc32=%08lX center_raw_bits=%08lX\n",
                   (unsigned long)g_e2_snapshot.frame_id,
                   (unsigned long)(g_e2_snapshot.timestamp_us >> 32),
                   (unsigned long)g_e2_snapshot.timestamp_us, (unsigned)DEPTH_FRAME_BYTES,
                   (unsigned long)g_e2_snapshot.frame_crc,
                   (unsigned long)eth_e2_center_bits());
            return;
        }

        /* measure frame rate */
        stop_time = platform_profiler_get_timestamp();
        frame_rate = (1.0f / (float)(platform_profiler_convert_to_us(stop_time - start_time))) * 1000000;
        start_time = stop_time;

        printf("Frame n. %lu @ %u fps\n", (unsigned long)frame.p_metadata->frame_counter, (unsigned int)frame_rate);

        /* swap capture and process buffers */
        capture_index = 1 - capture_index;
        process_index = 1 - process_index;

        if (is_first_frame) {
            is_first_frame = false;
        } else {
            stream_buffer_t *depth_stream = stream_buffers_find(&stream_buffers, "depth");
            uint8_t *depth_data = buffer_get_data(&depth_stream->buffer, 0);
#if CONF_DEPTH_VALIDATION
            uint32_t now_ms = HAL_GetTick();
            if ((uint32_t)(now_ms - last_depth_print_ms) >= 1000U) {
                last_depth_print_ms = now_ms;
                /* ZF32 is complete for the previous raw buffer, identified by this processed counter. */
                _print_depth_validation((const float *)depth_data, out_width, out_height, last_processed_frame_counter);
            }
#endif
#if CONF_DISPLAY_FRAME
            vl53l9_app_display_frame(&layer_config, depth_data, APP_DISPLAY_LAYER_DEPTH);
#if CONF_REFLECTANCE
            stream_buffer_t *refl_stream = stream_buffers_find(&stream_buffers, "reflectance");
            uint8_t *refl_data = buffer_get_data(&refl_stream->buffer, 0);
            vl53l9_app_display_frame(&refl_layer, refl_data, APP_DISPLAY_LAYER_REFLECTANCE);
#endif /* CONF_REFLECTANCE */
#elif CONF_PRINT_FRAME
            vl53l9_app_print_frame(depth_data, out_height, out_width);
#else
            (void)depth_stream;
            (void)depth_data;
#endif /* CONF_DISPLAY_FRAME || CONF_PRINT_FRAME */
        }
    }
}
