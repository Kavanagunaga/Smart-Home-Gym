/**
 ******************************************************************************
 * @file    vl53l9_app_common.h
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

#ifndef VL53L9_APP_H
#define VL53L9_APP_H

#include <stddef.h>
#include <stdint.h>

#include "media-c/buffer.h"
#include "media-c/capabilities.h"
#include "media-c/memory.h"
#include "media-c/stream_buffer.h"
#include "vl53l9_interface.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_DISPLAY_LAYER_DEPTH = 0,
    APP_DISPLAY_LAYER_REFLECTANCE,
} app_display_layer_t;

void vl53l9_app_handle_error(void);

capabilities_t *vl53l9_app_create_capabilities(uint16_t width, uint16_t height, const char *pixel_format);
void vl53l9_app_free_capabilities(capabilities_t *capabilities);

stream_buffer_t vl53l9_app_create_stream_buffer(const char *name, uint16_t size);
void vl53l9_app_free_stream_buffer(stream_buffer_t *stream_buffer);

buffer_t vl53l9_app_create_buffer(uint16_t size);
void vl53l9_app_free_buffer(buffer_t *buffer);

void vl53l9_app_print_frame(float *p_frame, size_t height, size_t width);
void vl53l9_app_display_frame(platform_display_layer_config_t *p_config, uint8_t *p_data, app_display_layer_t layer);

#ifdef __cplusplus
}
#endif

#endif
