/**
 ******************************************************************************
 * @file    vl53l9_calib.h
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

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define DSS_COEFFS_NB (10u)
#define AMP_COEFFS_NB (35u)

typedef struct {
    int16_t global_offset;
    int8_t distance_offset[54 * 42];
    int8_t optical_offset_x;
    int8_t optical_offset_y;
    float_t residual_offset_x;
    float_t residual_offset_y;
    float_t rad2perp_fov_gain;
    uint8_t amplitude_coeffs[AMP_COEFFS_NB]; // 5x7 coefficients grid (starting from bottom left)
    uint8_t amplitude_scaler;
    uint16_t amplitude_distance;
    uint16_t amplitude_exposure;
    uint8_t amplitude_reflectance;
    float_t dss_short_effective_spad[DSS_COEFFS_NB];
    float_t dss_long_effective_spad[DSS_COEFFS_NB];
} vl53l9_calib_data_t;

/**
 * @brief Parse and process raw calibration data
 * @param[in] buffer The OTP buffer to extract calibration data from
 * @param[out] p_data The calibration data structure to fill
 *
 * @note The buffer consists of the concatenation of otp sections 1 and 2
 */
void vl53l9_calib_parse_data(uint8_t *buffer, vl53l9_calib_data_t *p_data);

/**
 * @brief apply a dummy but "usable" default calibration
 *
 * @param calib default calibration ready to compute to use in the processing
 */
void vl53l9_calib_default_apply(vl53l9_calib_data_t *calib);

/**
 * @brief compute calibration ready to use into the context
 *
 * @param calib calibration to compute from
 * @param buffers buffers array to fill some of them
 * @param binning binning of the calibration to compute
 * @param width width of the images that will be processed
 * @param height height of the images that will be processed
 *
 * @retval MEDIA_ERROR_NONE everything went fine
 * @retval MEDIA_ERROR_UNKNOWN memory allocation or algo failed catastrophically
 */
int32_t compute_calibration_maps(const vl53l9_calib_data_t *calib, vl53l9_buffer_t *buffers, uint16_t binning,
                                 uint32_t width, uint32_t height);
