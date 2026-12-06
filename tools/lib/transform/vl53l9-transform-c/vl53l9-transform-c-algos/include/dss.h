/**
 ******************************************************************************
 * @file    dss.h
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

#ifdef __cplusplus
extern "C" {
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/**
 * @brief dss module constants and constants computed and/or extracted from OTP
 *
 * @note Based on Python algo R_1.0.4
 *
 * @param dss_lut aperture lut extracted from OTP
 * @param optical_offset_x horizontal optical offset extracted from OTP
 * @param optical_offset_y vertical optical offset extracted from OTP
 * @param dss_mode DSS mode configured, can be read from ISL
 * @param binning binning configured, can be read from ISL
 */
typedef struct dss_params_t {
    float_t dss_lut[10];
    int32_t optical_offset_x;
    int32_t optical_offset_y;
    uint32_t dss_mode;
    uint32_t binning;
} dss_params_t;

/**
 * @brief init params default values
 *
 * @note Based on Python algo R_1.0.4
 */
void vl53l9_algo_dss_init_default_params(dss_params_t *params);

/**
 * @brief compute dss key of a specific coordinate
 *
 * @note Based on Python algo R_1.0.4
 *
 * @note check errno after call
 *
 * @param dss_in input dss buffer, can bu NULL if dss mode is 0
 * @param params DSS constant parameters
 * @param width image width
 * @param line pixel vertical coordinate
 * @param column pixel horizontal coordinate
 * @param default_lut_key fixed LUT key read from ISL used for DSS mode 0
 *
 * @return uint8_t dss key of given coordinate
 */
uint8_t vl53l9_algo_get_single_dss_key(const uint8_t *dss_in, const dss_params_t *params, uint32_t width, uint32_t line,
                                       uint32_t column, uint8_t default_lut_key);

/**
 * @brief compute aperture from dss key of a specific coordinate
 *
 * @note Based on Python algo R_1.0.4
 *
 * @note check errno after call
 *
 * @param dss_key dss key of given coordinate
 * @param params DSS constant parameters
 * @param line pixel vertical coordinate
 * @param column pixel horizontal coordinate
 *
 * @return float_t aperture of given coordinate
 */
float_t vl53l9_algo_get_single_effective_spads(uint8_t dss_key, const dss_params_t *params, uint32_t line,
                                               uint32_t column);

/**
 * @brief compute aperture map
 *
 * @note Based on Python algo R_1.0.4
 *
 * @retval EXIT_SUCCESS algo ran successfuly
 * @retval EXIT_FAILURE algo ran into an issue, check errno
 *
 * @param dss_in DSS input map, can be NULL is dss mode is 0

 * @param dss_out output DSS map
 * @param effective_spads output aperture map
 * @param max_spad max element of the DSS lut

 * @param params DSS constant parameters
 * @param width image width
 * @param height image height
 * @param default_lut_key fixed LUT key read from ISL used for DSS mode 0
 */
int32_t vl53l9_algo_dss(const uint8_t *dss_in,

                        uint8_t *dss_out, float_t *effective_spads, float_t *max_spad,

                        const dss_params_t *params, uint32_t width, uint32_t height, uint8_t default_lut_key);

#ifdef __cplusplus
}
#endif
