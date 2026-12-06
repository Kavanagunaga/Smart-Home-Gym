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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "media-c/buffer.h"
#include "vl53l9.h"
#include "vl53l9_app_common.h"
#include "vl53l9_app_conf.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_interface.h"
#include "vl53l9_transform.h"
#include "vl53l9_utils.h"

#if defined(STM32N657xx)
#include "stm32n6xx.h" /* for SCB_InvalidateDCache_by_Addr */
#endif

#include "vl53l9_device_conf.h"

#if (NB_DEVICES < 2)
#error "This app requires at least two devices"
#endif

static int _update_device_address(void);

void vl53l9_app() {

    int ret;
    transform_t *p_transform[NB_DEVICES];
    vl53l9_device_t *p_dev = NULL;
    vl53l9_profile_t *p_profile = vl53l9_utils_get_profile(CONF_USECASE);

    uint8_t calib_data[NB_DEVICES][VL53L9_CALIB_DATA_SIZE];
    uint8_t i = 0;
    bool frame_ready_to_process[NB_DEVICES] = { 0 };

    uint16_t raw_buffer_size, frame_buffer_size; /* bytes */
    uint16_t in_width, in_height;                /* pixels */
    uint16_t out_width, out_height;              /* pixels */

    vl53l9_get_raw_buffer_size(p_profile->binning, p_profile->dss, &raw_buffer_size);
    vl53l9_utils_get_i3c_resolution(p_profile->binning, p_profile->dss, &in_width, &in_height);
    vl53l9_utils_get_frame_resolution(p_profile->binning, &out_width, &out_height);
    frame_buffer_size = out_width * out_height * sizeof(float);

    buffer_t in_raw_buf[NB_DEVICES];
    buffer_t out_depth_buf[NB_DEVICES];
    stream_buffers_t *stream_buffers[NB_DEVICES];

    /* perform sensor and bus reset */
    for (i = 0; i < NB_DEVICES; i++) {
        platform_power_reset(i);
    }

    /** if multiple devices share the same I3C bus we need to update their static addresses and instance id one by one
     * and ensure that each device has a unique address before starting I3C DAA (dynamic address assignment) */
#if (CONF_SHARED_I3C_BUS == 1)
    _update_device_address();
#endif

    platform_assign_dynamic_address();

    /* initialize sensor and retrieve calibration data */
    for (i = 0; i < NB_DEVICES; i++) {
        p_dev = vl53l9_get_device(i);

        ret = vl53l9_init(p_dev);
        if (ret) {
            vl53l9_app_handle_error();
        }
        ret = vl53l9_get_calib_data(p_dev, calib_data[i]);
        if (ret) {
            vl53l9_app_handle_error();
        }

        vl53l9_utils_set_profile(p_dev, p_profile);

        ret = vl53l9_set_sync_mode(p_dev, VL53L9_SYNC_MANUAL);
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* acknowledge to avoid stale interrupt event that may occur after reset */
        platform_acknowledge_event(i, PLATFORM_GPIO_IT_EVT);

        ret = vl53l9_start(p_dev);
        if (ret) {
            vl53l9_app_handle_error();
        }
    }

    /* allocate and initialize input and output buffers for each sensor */
    for (i = 0; i < NB_DEVICES; i++) {

        /* create processing pipeline */
        p_transform[i] = vl53l9_transform_create();

        /* initialize processing pipeline */
        ret = transform_initialize(p_transform[i]);
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* build and set stream capabilities */
        const char *raw_pixel_format = (p_profile->dss == VL53L9_DSS_DISABLE) ? "3DMX" : "3DMD";
        capabilities_t *raw_caps = vl53l9_app_create_capabilities(in_width, in_height, raw_pixel_format);
        capabilities_t *depth_caps = vl53l9_app_create_capabilities(out_width, out_height, "ZF32");

        ret = transform_set_stream_capabilities(p_transform[i], "raw", raw_caps);
        if (ret) {
            vl53l9_app_handle_error();
        }

        ret = transform_set_stream_capabilities(p_transform[i], "depth", depth_caps);
        if (ret) {
            vl53l9_app_handle_error();
        }

        vl53l9_app_free_capabilities(raw_caps);
        vl53l9_app_free_capabilities(depth_caps);

        /* set controls */

        /* NOTE: the following control is mandatory and must be set before calling prepare() */
        ret = transform_set_control(p_transform[i], "calib-buffer",
                                    (value_t){ .val.v_ptr = calib_data[i], .tid = VTID_POINTER });
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* check pipeline configuration and compute internal parameters required for processing */
        ret = transform_prepare(p_transform[i]);
        if (ret) {
            vl53l9_app_handle_error();
        }

        in_raw_buf[i] = vl53l9_app_create_buffer(raw_buffer_size);
        out_depth_buf[i] = vl53l9_app_create_buffer(frame_buffer_size);
        stream_buffers[i] = stream_buffers_new(2);

        stream_buffer_t raw_temp = { .name = "raw", .buffer = in_raw_buf[i] };
        stream_buffer_t depth_temp = { .name = "depth", .buffer = out_depth_buf[i] };
        stream_buffers_add(stream_buffers[i], &raw_temp);
        stream_buffers_add(stream_buffers[i], &depth_temp);
    }

    uint8_t current_sensor = 0;
    uint8_t next_sensor = (current_sensor + 1) % NB_DEVICES;
    uint8_t prev_sensor = (current_sensor - 1 + NB_DEVICES) % NB_DEVICES;

    uint32_t start_time[NB_DEVICES] = { 0 };
    float frame_rate[NB_DEVICES];
    bool frame_measurement_valid[NB_DEVICES] = { false };

    platform_profiler_enable();

    /* trigger sensor */
    start_time[current_sensor] = platform_profiler_get_timestamp();
    ret = vl53l9_trigger_frame(vl53l9_get_device(current_sensor));
    if (ret) {
        vl53l9_app_handle_error();
    }

    while (1) {

        vl53l9_device_t *p_dev_current = vl53l9_get_device(current_sensor);
        vl53l9_device_t *p_dev_next = vl53l9_get_device(next_sensor);
        uint8_t *p_raw_data_current = buffer_get_data(&in_raw_buf[current_sensor], 0);

        /* poll frame ready */
        ret = platform_wait_for_event(current_sensor, PLATFORM_GPIO_IT_EVT, 1000);
        if (ret) {
            vl53l9_app_handle_error();
        }
        platform_acknowledge_event(current_sensor, PLATFORM_GPIO_IT_EVT);
        /* preserve the timestamp of the frame that may be processed below. */
        uint32_t processing_start_time = start_time[prev_sensor];

        /* trigger next sensor */
        start_time[next_sensor] = platform_profiler_get_timestamp();
        ret = vl53l9_trigger_frame(p_dev_next);
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* get current sensor frame */
        ret = vl53l9_get_frame_async(p_dev_current, p_raw_data_current, raw_buffer_size);
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* process previous frame if it's ready */
        if (frame_ready_to_process[prev_sensor]) {
            ret = transform_process_stream(p_transform[prev_sensor], stream_buffers[prev_sensor]);
            if (ret) {
                vl53l9_app_handle_error();
            }

            uint32_t elapsed_us =
                platform_profiler_convert_to_us(platform_profiler_get_timestamp() - processing_start_time);
            if (elapsed_us > 0) {
                frame_rate[prev_sensor] = 1000000.0f / (float)elapsed_us;
                frame_measurement_valid[prev_sensor] = true;
            }

            frame_ready_to_process[prev_sensor] = false;
        } else {
            platform_delay(2);
        }

        ret = platform_wait_for_event(current_sensor, PLATFORM_I3C_DMA_RX_EVT, 1000);
        if (ret) {
            vl53l9_app_handle_error();
        }
        platform_acknowledge_event(current_sensor, PLATFORM_I3C_DMA_RX_EVT);

#if defined(STM32N657xx)
        /* invalidate cache to ensure data coherency with the DMA transfer */
        SCB_InvalidateDCache_by_Addr((uint32_t *)p_raw_data_current, raw_buffer_size);
#endif

        ret = vl53l9_get_frame_async_ack(p_dev_current, p_raw_data_current, raw_buffer_size);
        if (ret) {
            vl53l9_app_handle_error();
        }
        frame_ready_to_process[current_sensor] = true;

        if (frame_measurement_valid[prev_sensor]) {
            printf("id: %2d @ %d fps\n", prev_sensor, (int)frame_rate[prev_sensor]);
        }

        /* update sensor indices for the next iteration */
        prev_sensor = current_sensor;
        current_sensor = next_sensor;
        next_sensor = (current_sensor + 1) % NB_DEVICES;
    }
}

int _update_device_address(void) {

    int ret;
    uint8_t base_address = VL53L9_DEFAULT_7BIT_ADDRESS + 1; // to avoid collission with default address
    uint8_t base_instance_id = 1;                           // 0 being the default value
    vl53l9_device_t *p_dev = NULL;

    /* turn off all sensors */
    for (int i = 0; i < NB_DEVICES; i++) {
        platform_power_disable(i);
    }

    /* assign new addresses */
    for (int i = 0; i < NB_DEVICES; i++) {
        uint8_t new_address = base_address + i;
        uint8_t new_instance_id = base_instance_id + i;

        /* retrieve current device handler */
        p_dev = vl53l9_get_device(i);

        /* enable legacy mode to allow communication prior to dynamic address assignment */
        p_dev->bus_property |= PLATFORM_BUS_PROPERTY_I3C_LEGACY;

        /* power on the device */
        ret = platform_power_enable(i);
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* update static address and i3c instance id */
        ret = vl53l9_set_com_config(p_dev, new_address, new_instance_id);
        if (ret) {
            vl53l9_app_handle_error();
        }

        /* update address/instance_id in the hw config descriptor to ensure coherency between device and platform */
        p_dev->address = new_address;
        p_dev->instance_id = new_instance_id;

        /* test */
        uint32_t device_id = 0;
        ret = vl53l9_get_device_id(p_dev, &device_id);
        if (ret) {
            vl53l9_app_handle_error();
        }
        printf("id: %2d device_id: 0x%08lx\n", i, (unsigned long)device_id);

        /* disable legacy mode after static address has been updated */
        p_dev->bus_property &= ~PLATFORM_BUS_PROPERTY_I3C_LEGACY;
    }

    return ret;
}
