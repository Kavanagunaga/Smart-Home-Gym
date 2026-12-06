/**
 ******************************************************************************
 * @file    vl53l9_controls.c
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

#include "vl53l9_controls.h"
#include "vl53l9_strings.h"

#include "depth16.h"
#include "sharpener.h"

#include <media-c/control.h>
#include <media-c/controls.h>
#include <media-c/error.h>
#include <media-c/spec.h>
#include <media-c/value.h>

#include <stddef.h>
#include <stdint.h>

#define CTRL_DEFAULT_SPEC { { 0 }, { 0 }, (vtid_t)0 }

typedef enum {
    CONTROL_ID_BYPASS_R2P_ALGO,
    CONTROL_ID_BYPASS_TNR_ALGO,
    CONTROL_ID_BYPASS_R2P_FILTER,
    CONTROL_ID_BYPASS_CONFIDENCE_FILTER,
    CONTROL_ID_BYPASS_REFLECTANCE_FILTER,
    CONTROL_ID_BYPASS_SHARPENER_FILTER,
    CONTROL_ID_BYPASS_FLYING_PIXEL_FILTER,
    CONTROL_ID_CALIB_BUFFER, // NOTE: this control is mandatory
    CONTROL_ID_COVER_GLASS,
    CONTROL_ID_TNR_RESET_MEMORY,
    CONTROL_ID_TNR_MAX_COUNTER,
    CONTROL_ID_MINIMUM_REFLECTANCE,
    CONTROL_ID_CONF_THRESHOLD_SCALER,
    CONTROL_ID_CONF_THRESHOLD_SCALER_CG,
    CONTROL_ID_SHARP_OPTIMIZATION,
    CONTROL_ID_SHARP_SIGNAL_THRESHOLD,
    CONTROL_ID_SHARP_RECOVERY_MODE,
    CONTROL_ID_SHARP_RECOVERY_SIGNAL,
    CONTROL_ID_REPLACE_DISTANCE,
    CONTROL_ID_DEPTH16_FORMAT,
    CONTROL_ID_MAX // NOTE: keep this entry at the end
} control_id_e;

static control_t static_default_control_list[] = {
    { .name = CTRL_BYPASS_R2P_ALGO_NAME,
      .nick = CTRL_BYPASS_R2P_ALGO_NAME,
      .description = CTRL_BYPASS_R2P_ALGO_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_R2P_ALGO,
      .value = { .val.v_bool = false, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_BYPASS_TNR_ALGO_NAME,
      .nick = CTRL_BYPASS_TNR_ALGO_NAME,
      .description = CTRL_BYPASS_TNR_ALGO_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_TNR_ALGO,
#if (VL53L9_TRANSFORM_LIGHT == 1)
      .value = { .val.v_bool = true, .tid = VTID_BOOL },
#else
      .value = { .val.v_bool = false, .tid = VTID_BOOL },
#endif
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_BYPASS_R2P_FILTER_NAME,
      .nick = CTRL_BYPASS_R2P_FILTER_NAME,
      .description = CTRL_BYPASS_R2P_FILTER_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_R2P_FILTER,
      .value = { .val.v_bool = false, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_BYPASS_CONFIDENCE_FILTER_NAME,
      .nick = CTRL_BYPASS_CONFIDENCE_FILTER_NAME,
      .description = CTRL_BYPASS_CONFIDENCE_FILTER_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_CONFIDENCE_FILTER,
      .value = { .val.v_bool = false, VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_BYPASS_REFLECTANCE_FILTER_NAME,
      .nick = CTRL_BYPASS_REFLECTANCE_FILTER_NAME,
      .description = CTRL_BYPASS_REFLECTANCE_FILTER_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_REFLECTANCE_FILTER,
      .value = { .val.v_bool = false, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_BYPASS_SHARPENER_FILTER_NAME,
      .nick = CTRL_BYPASS_SHARPENER_FILTER_NAME,
      .description = CTRL_BYPASS_SHARPENER_FILTER_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_SHARPENER_FILTER,
      .value = { .val.v_bool = true, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_BYPASS_FLYING_PIXEL_FILTER_NAME,
      .nick = CTRL_BYPASS_FLYING_PIXEL_FILTER_NAME,
      .description = CTRL_BYPASS_FLYING_PIXEL_FILTER_DESCRIPTION,
      .quark = CONTROL_ID_BYPASS_FLYING_PIXEL_FILTER,
      .value = { .val.v_bool = true, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_CALIB_BUFFER_NAME,
      .nick = CTRL_CALIB_BUFFER_NAME,
      .description = CTRL_CALIB_BUFFER_DESCRIPTION,
      .quark = CONTROL_ID_CALIB_BUFFER,
      .value = { .val.v_ptr = NULL, .tid = VTID_POINTER },
      .type = VTID_POINTER,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_COVER_GLASS_NAME,
      .nick = CTRL_COVER_GLASS_NAME,
      .description = CTRL_COVER_GLASS_DESCRIPTION,
      .quark = CONTROL_ID_COVER_GLASS,
      .value = { .val.v_bool = false, VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_TNR_RESET_MEMORY_NAME,
      .nick = CTRL_TNR_RESET_MEMORY_NAME,
      .description = CTRL_TNR_RESET_MEMORY_DESCRIPTION,
      .quark = CONTROL_ID_TNR_RESET_MEMORY,
      .value = { .val.v_bool = false, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_TNR_MAX_COUNTER_NAME,
      .nick = CTRL_TNR_MAX_COUNTER_NAME,
      .description = CTRL_TNR_MAX_COUNTER_DESCRIPTION,
      .quark = CONTROL_ID_TNR_MAX_COUNTER,
      .value = { .val.v_uint32 = 16u, .tid = VTID_UINT32 },
      .type = VTID_UINT32,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_MINIMUM_REFLECTANCE_NAME,
      .nick = CTRL_MINIMUM_REFLECTANCE_NAME,
      .description = CTRL_MINIMUM_REFLECTANCE_DESCRIPTION,
      .quark = CONTROL_ID_MINIMUM_REFLECTANCE,
      .value = { .val.v_float = 1.5f, .tid = VTID_FLOAT },
      .type = VTID_FLOAT,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = { .min.v_float = 0.0f, .max.v_float = 5.0f, .tid = VTID_FLOAT } },
    { .name = CTRL_CONF_THRESHOLD_SCALER_NAME,
      .nick = CTRL_CONF_THRESHOLD_SCALER_NAME,
      .description = CTRL_CONF_THRESHOLD_SCALER_DESCRIPTION,
      .quark = CONTROL_ID_CONF_THRESHOLD_SCALER,
      .value = { .val.v_float = 1.0f, .tid = VTID_FLOAT },
      .type = VTID_FLOAT,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = { .min.v_float = 0.0f, .max.v_float = 4.0f, .tid = VTID_FLOAT } },
    { .name = CTRL_CONF_THRESHOLD_SCALER_CG_NAME,
      .nick = CTRL_CONF_THRESHOLD_SCALER_CG_NAME,
      .description = CTRL_CONF_THRESHOLD_SCALER_CG_DESCRIPTION,
      .quark = CONTROL_ID_CONF_THRESHOLD_SCALER_CG,
      .value = { .val.v_float = 1.0f, .tid = VTID_FLOAT },
      .type = VTID_FLOAT,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = { .min.v_float = 0.0f, .max.v_float = 4.0f, .tid = VTID_FLOAT } },
    { .name = CTRL_SHARP_OPTIMIZATION_NAME,
      .nick = CTRL_SHARP_OPTIMIZATION_NAME,
      .description = CTRL_SHARP_OPTIMIZATION_DESCRIPTION,
      .quark = CONTROL_ID_SHARP_OPTIMIZATION,
      .value = { .val.v_uint32 = (uint32_t)SHARPENER_MODE_OPTIM, .tid = VTID_UINT32 },
      .type = VTID_UINT32,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = { .min.v_uint = 1u, .max.v_uint = 2u, .tid = VTID_UINT32 } },
    { .name = CTRL_SHARP_SIGNAL_THRESHOLD_NAME,
      .nick = CTRL_SHARP_SIGNAL_THRESHOLD_NAME,
      .description = CTRL_SHARP_SIGNAL_THRESHOLD_DESCRIPTION,
      .quark = CONTROL_ID_SHARP_SIGNAL_THRESHOLD,
      .value = { .val.v_float = 0.05f, .tid = VTID_FLOAT },
      .type = VTID_FLOAT,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_SHARP_RECOVERY_MODE_NAME,
      .nick = CTRL_SHARP_RECOVERY_MODE_NAME,
      .description = CTRL_SHARP_RECOVERY_MODE_DESCRIPTION,
      .quark = CONTROL_ID_SHARP_RECOVERY_MODE,
      .value = { .val.v_bool = false, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_SHARP_RECOVERY_SIGNAL_NAME,
      .nick = CTRL_SHARP_RECOVERY_SIGNAL_NAME,
      .description = CTRL_SHARP_RECOVERY_SIGNAL_DESCRIPTION,
      .quark = CONTROL_ID_SHARP_RECOVERY_SIGNAL,
      .value = { .val.v_float = 4.0f, .tid = VTID_FLOAT },
      .type = VTID_FLOAT,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_REPLACE_DISTANCE_NAME,
      .nick = CTRL_REPLACE_DISTANCE_NAME,
      .description = CTRL_REPLACE_DISTANCE_DESCRIPTION,
      .quark = CONTROL_ID_REPLACE_DISTANCE,
      .value = { .val.v_bool = true, .tid = VTID_BOOL },
      .type = VTID_BOOL,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = CTRL_DEFAULT_SPEC },
    { .name = CTRL_DEPTH16_FORMAT_NAME,
      .nick = CTRL_DEPTH16_FORMAT_NAME,
      .description = CTRL_DEPTH16_FORMAT_DESCRIPTION,
      .quark = CONTROL_ID_DEPTH16_FORMAT,
      .value = { .val.v_uint32 = (uint32_t)DEPTH16_FORMAT_3DMAX, .tid = VTID_UINT32 },
      .type = VTID_UINT32,
      .flags = CTRL_FLAGS_READABLE | CTRL_FLAGS_WRITABLE,
      .spec = { .min.v_uint = 0u, .max.v_uint = 2u, .tid = VTID_UINT32 } }
};

static controls_t static_default_controls = { .items = static_default_control_list,
                                              .size = sizeof(static_default_control_list) / sizeof(control_t),
                                              .capacity = sizeof(static_default_control_list) / sizeof(control_t),
                                              .item_size = sizeof(control_t) };

controls_t *vl53l9_create_controls(void) {
    controls_t *controls = controls_new((size_t)CONTROL_ID_MAX);

    for (size_t i = (size_t)0u; i < (size_t)CONTROL_ID_MAX; ++i) {
        controls_add(controls, &static_default_control_list[i]);
    }

    return controls;
}

void vl53l9_destroy_controls(controls_t *controls) {
    controls_free(controls, NULL);
}

vl53l9_controls_t vl53l9_create_control_struct(const controls_t *controls) {
    vl53l9_controls_t pointers;
    pointers.bypass_r2p_algo = &controls_find(controls, CTRL_BYPASS_R2P_ALGO_NAME)->value.val.v_bool;
    pointers.bypass_tnr_algo = &controls_find(controls, CTRL_BYPASS_TNR_ALGO_NAME)->value.val.v_bool;
    pointers.bypass_r2p_filter = &controls_find(controls, CTRL_BYPASS_R2P_FILTER_NAME)->value.val.v_bool;
    pointers.bypass_confidence_filter = &controls_find(controls, CTRL_BYPASS_CONFIDENCE_FILTER_NAME)->value.val.v_bool;
    pointers.bypass_reflectance_filter =
        &controls_find(controls, CTRL_BYPASS_REFLECTANCE_FILTER_NAME)->value.val.v_bool;
    pointers.bypass_sharpener_filter = &controls_find(controls, CTRL_BYPASS_SHARPENER_FILTER_NAME)->value.val.v_bool;
    pointers.bypass_flying_pixel_filter =
        &controls_find(controls, CTRL_BYPASS_FLYING_PIXEL_FILTER_NAME)->value.val.v_bool;
    pointers.calib_buffer = &controls_find(controls, CTRL_CALIB_BUFFER_NAME)->value.val.v_ptr;
    pointers.cover_glass = &controls_find(controls, CTRL_COVER_GLASS_NAME)->value.val.v_bool;
    pointers.tnr_reset_memory = &controls_find(controls, CTRL_TNR_RESET_MEMORY_NAME)->value.val.v_bool;
    pointers.tnr_max_counter = &controls_find(controls, CTRL_TNR_MAX_COUNTER_NAME)->value.val.v_uint32;
    pointers.minimum_reflectance = &controls_find(controls, CTRL_MINIMUM_REFLECTANCE_NAME)->value.val.v_float;
    pointers.conf_threshold_scaler = &controls_find(controls, CTRL_CONF_THRESHOLD_SCALER_NAME)->value.val.v_float;
    pointers.conf_threshold_scaler_cover_glass =
        &controls_find(controls, CTRL_CONF_THRESHOLD_SCALER_CG_NAME)->value.val.v_float;
    pointers.sharp_optimization = &controls_find(controls, CTRL_SHARP_OPTIMIZATION_NAME)->value.val.v_uint32;
    pointers.sharp_signal_threshold_factor =
        &controls_find(controls, CTRL_SHARP_SIGNAL_THRESHOLD_NAME)->value.val.v_float;
    pointers.sharp_recovery_mode = &controls_find(controls, CTRL_SHARP_RECOVERY_MODE_NAME)->value.val.v_bool;
    pointers.sharp_recovery_signal_threshold_factor =
        &controls_find(controls, CTRL_SHARP_RECOVERY_SIGNAL_NAME)->value.val.v_float;
    pointers.replace_distance = &controls_find(controls, CTRL_REPLACE_DISTANCE_NAME)->value.val.v_bool;
    pointers.depth16_format = &controls_find(controls, CTRL_DEPTH16_FORMAT_NAME)->value.val.v_uint32;

    return pointers;
}

int32_t vl53l9_get_control(const controls_t *controls, const char *name, value_t *value) {
    if ((controls == NULL) || (name == NULL) || (value == NULL)) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    control_t *ctrl = controls_find(controls, name);
    if (ctrl == NULL) {
        return MEDIA_ERROR_NOT_FOUND;
    }

    value->tid = ctrl->value.tid;
    value->val = ctrl->value.val;

    return MEDIA_ERROR_NONE;
}

int32_t vl53l9_set_control(controls_t *controls, const char *name, const value_t value) {
    if ((controls == NULL) || (name == NULL) || (value.tid == VTID_INVALID)) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    control_t *ctrl = controls_find(controls, name);
    if (ctrl == NULL) {
        return MEDIA_ERROR_NOT_FOUND;
    } else if (ctrl->value.tid != value.tid) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    ctrl->value.val = value.val;

    return MEDIA_ERROR_NONE;
}

controls_t *vl53l9_get_static_default_controls(void) {
    return &static_default_controls;
}
