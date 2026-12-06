/**
 ******************************************************************************
 * @file    vl53l9_app_common.c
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

#include <stdio.h>
#include <stdlib.h>

#include "vl53l9_app_common.h"

#include "vl53l9.h"
#include "vl53l9_device_conf.h"

#define MAX(x, y) (((x) > (y)) ? (x) : (y))
#define MIN(x, y) (((x) < (y)) ? (x) : (y))

void vl53l9_app_handle_error(void) {
    for (uint8_t id = 0; id < NB_DEVICES; id++) {
        vl53l9_status_t status = { 0 };
        vl53l9_device_t *p_dev = vl53l9_get_device(id);
        int ret = vl53l9_get_status(p_dev, &status);

        printf("VL53L9 device %u status:\n", id);
        if (ret) {
            printf("  unable to retrieve status, error = %d\n", ret);
            continue;
        }

        printf("  fsm = %u\n", status.fsm);
        printf("  command = %u\n", status.command);
        printf("  firmware = %u\n", status.firmware);
        printf("  errors: vhv_overvoltage=%u, vhv_undervoltage=%u, spad_supply_overload=%u, hvboost_limit=%u,\n"
               "          sof_outside_blanking=%u, pll_lock=%u, ref_array=%u, internal_fw=%u\n",
               status.error.vhv_overvoltage, status.error.vhv_undervoltage, status.error.spad_supply_overload,
               status.error.hvboost_limit, status.error.sof_outside_blanking, status.error.pll_lock,
               status.error.ref_array, status.error.internal_fw);
        printf("  laser_driver = %u %u %u %u %u\n", status.laser_driver[0], status.laser_driver[1],
               status.laser_driver[2], status.laser_driver[3], status.laser_driver[4]);
    }

    while (1) {
        // NOTE: add specific error handling procedure here
    }
}

capabilities_t *vl53l9_app_create_capabilities(uint16_t width, uint16_t height, const char *pixel_format) {
    property_t format_prop = { "format", { .val.v_string = pixel_format, .tid = VTID_STRING } };
    property_t width_prop = { "width", { .val.v_uint32 = width, .tid = VTID_UINT32 } };
    property_t height_prop = { "height", { .val.v_uint32 = height, .tid = VTID_UINT32 } };

    properties_t *properties = properties_new(3);
    properties_add(properties, &format_prop);
    properties_add(properties, &width_prop);
    properties_add(properties, &height_prop);
    return capabilities_new_simple(&properties);
}

static void _free_capability_properties(void *item) {
    properties_free(*(properties_t **)item, NULL);
}

void vl53l9_app_free_capabilities(capabilities_t *capabilities) {
    capabilities_free(capabilities, _free_capability_properties);
}

stream_buffer_t vl53l9_app_create_stream_buffer(const char *name, uint16_t size) {
    return (stream_buffer_t){ .name = name, .buffer = vl53l9_app_create_buffer(size) };
}

buffer_t vl53l9_app_create_buffer(uint16_t size) {
    memories_t *memories = memories_new(1);
    if (memories == NULL) {
        vl53l9_app_handle_error();
    }

    size_t size_aligned = (size + 31U) & ~31U;
    memory_t memory = {
        .data = aligned_alloc(32, size_aligned),
        .offset = 0,
        .size = size,
        .maxsize = size_aligned,
        .flags = MEM_FLAG_NONE,
    };

    if (memory.data == NULL) {
        vl53l9_app_handle_error();
    }

    memories_add(memories, &memory);
    return (buffer_t){ .memories = memories, .nb = 1 };
}

void vl53l9_app_free_buffer(buffer_t *buffer) {
    if (buffer == NULL || buffer->memories == NULL) {
        return;
    }

    for (size_t index = 0; index < memories_size(buffer->memories); index++) {
        memory_t *memory = memories_get(buffer->memories, index);
        free(memory->data);
    }

    memories_free(buffer->memories, NULL);
    buffer->memories = NULL;
    buffer->nb = 0;
}

void vl53l9_app_print_frame(float *p_frame, size_t height, size_t width) {
    static const char ascii_chars[] = "@%#*+=-:. ";
    uint32_t min = UINT32_MAX;
    uint32_t max = 0;

    printf("\033[%d;%dH", 0, 0); /* set cursor position to top-left */

    for (size_t index = 0; index < height * width; index++) {
        uint32_t value = (uint32_t)p_frame[index];
        min = MIN(value, min);
        max = MAX(value, max);
    }

    uint32_t average = (uint32_t)((max - min) * 0.05f);
    min = MAX(min - average, 0);
    max = MIN(max + average, UINT32_MAX);

    for (size_t y = 0; y < height; y++) {
        for (size_t x = 0; x < width; x++) {
            size_t pixel_index = y * width + x;
            uint32_t value = (uint32_t)p_frame[pixel_index];
            uint32_t range = max - min;
            size_t ascii_index = range == 0 ? 0 : (value - min) * (sizeof(ascii_chars) - 1) / range;
            ascii_index = MIN(ascii_index, sizeof(ascii_chars) - 1);
            printf("%c", ascii_chars[ascii_index]);
        }
        printf("\n");
    }
}

void vl53l9_app_display_frame(platform_display_layer_config_t *p_config, uint8_t *p_data, app_display_layer_t layer) {
    const uint32_t stride = p_config->x_size * p_config->scaler;
    uint8_t *p_frame_buffer = (uint8_t *)p_config->frame_buffer;

    for (uint32_t row = 0; row < p_config->y_size; row++) {
        for (uint32_t column = 0; column < p_config->x_size; column++) {
            const uint32_t source_index = row * p_config->x_size + column;
            uint8_t pixel_value = 0;

            switch (layer) {
            case APP_DISPLAY_LAYER_DEPTH: {
                const float *p_depth = (const float *)p_data;
                const float filtered_pixel_distance = 12000.0f;
                const uint32_t depth_mm_per_color_step = 38; /* max_distance_mm / sizeof(color_lut) --> 9600 / 255 */

                if (p_depth[source_index] >= filtered_pixel_distance) {
                    pixel_value = 255; /* last entry in lut is reserved for filtered pixels */
                } else {
                    const uint32_t depth_value = (uint32_t)(p_depth[source_index] / depth_mm_per_color_step);
                    pixel_value = (uint8_t)((depth_value > 254) ? 254 : depth_value);
                }
                break;
            }
            case APP_DISPLAY_LAYER_REFLECTANCE: {
                const float *p_reflectance = (const float *)p_data;
                const float reflectance = p_reflectance[source_index];

                /* scale reflectance to 0-255 range */
                if (reflectance >= 127.5f) {
                    pixel_value = 255;
                } else if (reflectance > 0.0f) {
                    pixel_value = (uint8_t)(reflectance * 2.0f);
                }
                break;
            }
            default:
                return;
            }

            for (uint32_t layer_row = 0; layer_row < p_config->scaler; layer_row++) {
                for (uint32_t layer_column = 0; layer_column < p_config->scaler; layer_column++) {
                    const uint32_t upscaled_x = column * p_config->scaler + layer_column;
                    const uint32_t upscaled_y = row * p_config->scaler + layer_row;
                    p_frame_buffer[upscaled_y * stride + upscaled_x] = pixel_value;
                }
            }
        }
    }
}
