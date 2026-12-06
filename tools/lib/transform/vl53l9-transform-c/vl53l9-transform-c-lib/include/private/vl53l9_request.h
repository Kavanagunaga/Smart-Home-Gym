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

#pragma once

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief requested input and output stream state
 *
 * @details the structure stores the requested input and output formats together with their dimensions
 */
typedef struct {
    bool is_input_requested;
    bool does_input_has_dss;
    uint32_t input_width;
    uint32_t input_height;

    bool is_output_requested;
    bool is_depth_requested;
    bool is_depth16_requested;
    bool is_pointcloud_requested;
    bool is_any_depth_requested;
    bool is_amplitude_requested;
    bool is_ambient_requested;
    bool is_confidence_requested;
    bool is_reflectance_requested;
    bool is_status_requested;
    uint32_t output_width;
    uint32_t output_height;
} request_t;

/**
 * @brief initialize a request with no input or output formats selected
 *
 * @return a request initialized to its default state
 */
request_t init_request(void);

/**
 * @brief reset a request to its default state
 *
 * @param request request to reset
 */
void reset_request(request_t *request);

/**
 * @brief check whether a format is requested
 *
 * @param request request to inspect
 * @param format format identifier to check
 *
 * @return true if the format is requested, otherwise false
 */
bool is_format_requested(const request_t *request, const char *format);

/**
 * @brief add a format request and its dimensions to a request
 *
 * @details input formats update the input state, output formats update the output state
 *
 * @param format format identifier to add
 * @param width width of the requested format
 * @param height height of the requested format
 * @param request request to update
 */
void edit_request(const char *format, const uint32_t *width, const uint32_t *height, request_t *request);
