/**
 ******************************************************************************
 * @file    vl53l9_controls.h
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

#include "media-c/controls.h"

#include <math.h>
#include <stdint.h>

/**
 * @brief convenience structure used to store pointer to control values
 */
typedef struct {
    bool *bypass_r2p_algo;
    bool *bypass_tnr_algo;
    bool *bypass_r2p_filter;
    bool *bypass_confidence_filter;
    bool *bypass_reflectance_filter;
    bool *bypass_sharpener_filter;
    bool *bypass_flying_pixel_filter;
    void **calib_buffer;
    bool *cover_glass;
    bool *tnr_reset_memory;
    uint32_t *tnr_max_counter;
    float_t *minimum_reflectance;
    float_t *conf_threshold_scaler;
    float_t *conf_threshold_scaler_cover_glass;
    uint32_t *sharp_optimization;
    float_t *sharp_signal_threshold_factor;
    bool *sharp_recovery_mode;
    float_t *sharp_recovery_signal_threshold_factor;
    bool *replace_distance;
    uint32_t *depth16_format;
} vl53l9_controls_t;

/**
 * @brief create controls structure from default values on heap
 */
controls_t *vl53l9_create_controls(void);

/**
 * @brief free container given in argument
 *
 * @param controls container to free
 */
void vl53l9_destroy_controls(controls_t *controls);

/**
 * @brief create the convenience struct from the initialized controls container
 *
 * @param controls initialized controls container
 * @return vl53l9_controls_t pointer pointing to data in the controls container
 */
vl53l9_controls_t vl53l9_create_control_struct(const controls_t *controls);

/**
 * @brief get control
 */
int32_t vl53l9_get_control(const controls_t *controls, const char *name, value_t *value);

/**
 * @brief set control
 */
int32_t vl53l9_set_control(controls_t *controls, const char *name, const value_t value);

/**
 * @brief return a pointer to the staticaly defined control list with default values
 *
 * @return const controls_t*
 */
controls_t *vl53l9_get_static_default_controls(void);
