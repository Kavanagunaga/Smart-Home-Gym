/**
 ******************************************************************************
 * @file    vl53l9_context.c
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

#include "vl53l9_context.h"
#include "vl53l9_buffers.h"
#include "vl53l9_calib.h"
#include "vl53l9_controls.h"

#include "sharpener.h"
#include "tnr.h"

#include <string.h>

_context_t init_context(void) {
    _context_t default_context;
    default_context.is_first_frame = true;

    default_context.request = init_request();
    default_context.buffers = create_buffers();
    default_context.controls_container = vl53l9_create_controls();
    default_context.controls = vl53l9_create_control_struct(default_context.controls_container);

    default_context.max_spads = 0.0f;
    memset(&default_context.tnr, 0, sizeof(default_context.tnr));
    memset(&default_context.sharpener, 0, sizeof(default_context.sharpener));

    vl53l9_calib_default_apply(&default_context.calib);

    return default_context;
}

void reset_context(_context_t *context) {
    context->is_first_frame = true;

    reset_request(&context->request);
    destroy_buffers(context->buffers);
    context->buffers = create_buffers();
    vl53l9_destroy_controls(context->controls_container);
    context->controls_container = vl53l9_create_controls();
    context->controls = vl53l9_create_control_struct(context->controls_container);

    context->max_spads = 0.0f;
    vl53l9_algo_tnr_destroy_dynamic_context(context->tnr, free);
    memset(&context->tnr, 0, sizeof(context->tnr));
    vl53l9_algo_sharpener_destroy_dynamic_context(context->sharpener, free);
    memset(&context->sharpener, 0, sizeof(context->sharpener));

    vl53l9_calib_default_apply(&context->calib);
}
