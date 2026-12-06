/**
 ******************************************************************************
 * @file    vl53l9_request.h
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

#include "vl53l9_request.h"
#include "vl53l9_streams.h"

#include <stdint.h>
#include <string.h>

request_t init_request(void) {
    return (request_t){ .is_input_requested = false,
                        .does_input_has_dss = false,
                        .input_width = 0u,
                        .input_height = 0u,

                        .is_output_requested = false,
                        .is_depth_requested = false,
                        .is_depth16_requested = false,
                        .is_pointcloud_requested = false,
                        .is_any_depth_requested = false,
                        .is_amplitude_requested = false,
                        .is_ambient_requested = false,
                        .is_confidence_requested = false,
                        .is_reflectance_requested = false,
                        .is_status_requested = false,
                        .output_width = 0u,
                        .output_height = 0u };
}

void reset_request(request_t *request) {
    request_t default_request = init_request();
    (void)memcpy(request, &default_request, sizeof(*request));
}

bool is_format_requested(const request_t *request, const char *format) {
    if (!(bool)strcmp(format, VL53L9_PXF_RAW_WITH_DSS)) {
        return request->does_input_has_dss;
    } else if (!(bool)strcmp(format, VL53L9_PXF_RAW_WITHOUT_DSS)) {
        return !request->does_input_has_dss;
    } else if (!(bool)strcmp(format, VL53L9_PXF_DEPTH)) {
        return request->is_depth_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_DEPTH16)) {
        return request->is_depth16_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_POINTCLOUD)) {
        return request->is_pointcloud_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_AMPLITUDE)) {
        return request->is_amplitude_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_AMBIENT)) {
        return request->is_ambient_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_CONFIDENCE)) {
        return request->is_confidence_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_REFLECTANCE)) {
        return request->is_reflectance_requested;
    } else if (!(bool)strcmp(format, VL53L9_PXF_CUSTOM)) {
        return request->is_status_requested;
    } else {
        return false;
    }
}

void edit_request(const char *format, const uint32_t *width, const uint32_t *height, request_t *request) {
    if (!(bool)strcmp(format, VL53L9_PXF_RAW_WITH_DSS)) {
        request->is_input_requested = true;
        request->does_input_has_dss = true;
        request->input_width = *width;
        request->input_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_RAW_WITHOUT_DSS)) {
        request->is_input_requested = true;
        request->does_input_has_dss = false;
        request->input_width = *width;
        request->input_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_DEPTH)) {
        request->is_output_requested = true;
        request->is_depth_requested = true;
        request->is_depth16_requested = false;
        request->is_pointcloud_requested = false;
        request->is_any_depth_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_DEPTH16)) {
        request->is_output_requested = true;
        request->is_depth_requested = false;
        request->is_depth16_requested = true;
        request->is_pointcloud_requested = false;
        request->is_any_depth_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_POINTCLOUD)) {
        request->is_output_requested = true;
        request->is_depth_requested = false;
        request->is_depth16_requested = false;
        request->is_pointcloud_requested = true;
        request->is_any_depth_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_AMPLITUDE)) {
        request->is_output_requested = true;
        request->is_amplitude_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_AMBIENT)) {
        request->is_output_requested = true;
        request->is_ambient_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_CONFIDENCE)) {
        request->is_output_requested = true;
        request->is_confidence_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_REFLECTANCE)) {
        request->is_output_requested = true;
        request->is_reflectance_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    } else if (!(bool)strcmp(format, VL53L9_PXF_CUSTOM)) {
        request->is_output_requested = true;
        request->is_status_requested = true;
        request->output_width = *width;
        request->output_height = *height;
    }
}
