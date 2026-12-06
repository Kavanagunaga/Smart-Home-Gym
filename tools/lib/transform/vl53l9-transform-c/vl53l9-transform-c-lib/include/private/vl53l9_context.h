/**
 ******************************************************************************
 * @file    vl53l9_context.h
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

#include "vl53l9_buffers.h"
#include "vl53l9_calib.h"
#include "vl53l9_controls.h"
#include "vl53l9_request.h"

#include "sharpener.h"
#include "tnr.h"

#include "media-c/properties.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    /* custom */
    bool is_first_frame;

    request_t request;
    vl53l9_buffer_t *buffers;
    controls_t *controls_container;
    vl53l9_controls_t controls;

    /* algo context */
    float_t max_spads; // computed by dss algo each frame
    tnr_context_t tnr;
    sharpener_context_t sharpener;

    /* calibration data */
    vl53l9_calib_data_t calib;
} _context_t;

/**
 * @brief initialize a context with default request, buffers, controls, algo contexts, and raw calibration data
 *
 * @return initialized context
 */
_context_t init_context(void);

/**
 * @brief reset an existing context to default, see init_context()
 *
 * @param context context to reset
 */
void reset_context(_context_t *context);
