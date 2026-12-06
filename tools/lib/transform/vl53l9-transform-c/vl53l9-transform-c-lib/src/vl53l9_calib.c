/**
 ******************************************************************************
 * @file    vl53l9_calib.c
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

#include "vl53l9_calib.h"
#include "vl53l9_buffers.h"
#include "vl53l9_context.h"
#include "vl53l9_debug_print.h"
#include "vl53l9_macros.h"

#include "radial_to_perp.h"
#include "ratenorm.h"

#include "media-c/error.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h> // memcpy

#define DEBUG_SETTINGS_ADDR (0x5CCU)
#define OTP_SECTION_1_ADDR  (0x6E8U)
#define OTP_SECTION_2_ADDR  (0xD18U)

#define DEBUG_SETTINGS_OFFSET (0x0000U)
#define OTP_SECTION_1_OFFSET  (OTP_SECTION_1_ADDR - DEBUG_SETTINGS_ADDR)
#define OTP_SECTION_2_OFFSET  (OTP_SECTION_2_ADDR - DEBUG_SETTINGS_ADDR)

#define DSS_SHORT_EFF_SPAD(N) (DEBUG_SETTINGS_OFFSET + ((N) * 0x2U) + 0x0058U)
#define DSS_LONG_EFF_SPAD(N)  (DEBUG_SETTINGS_OFFSET + ((N) * 0x2U) + 0x00d8U)

#define GLOBAL_DIST_OFFSET  (OTP_SECTION_1_OFFSET + 0x0004U)
#define OPTICAL_OFFSET_X    (OTP_SECTION_1_OFFSET + 0x0420U)
#define OPTICAL_OFFSET_Y    (OTP_SECTION_1_OFFSET + 0x0421U)
#define RESIDUAL_OFFSET_X   (OTP_SECTION_1_OFFSET + 0x0422U)
#define RESIDUAL_OFFSET_Y   (OTP_SECTION_1_OFFSET + 0x0423U)
#define RAD2PERP_FOV_GAIN   (OTP_SECTION_1_OFFSET + 0x043cU)
#define CAL_AMP_COEFF       (OTP_SECTION_1_OFFSET + 0x0598U)
#define CAL_AMP_SCALER      (OTP_SECTION_1_OFFSET + 0x05bbU)
#define CAL_AMP_DISTANCE    (OTP_SECTION_1_OFFSET + 0x05bcU)
#define CAL_AMP_EXPO        (OTP_SECTION_1_OFFSET + 0x05beU)
#define CAL_AMP_REFLECTANCE (OTP_SECTION_1_OFFSET + 0x05c0U)

#define DIST_OFFSET_0_945 (OTP_SECTION_1_OFFSET + 0x0008U)
#define DIST_OFFSET_1_315 (OTP_SECTION_1_OFFSET + 0x0440U)
#define DIST_OFFSET_2_441 (OTP_SECTION_2_OFFSET + 0x0000U)

static int8_t compute_distance_offset(uint8_t *p_buffer, size_t index, uint8_t pos);

// TODO: this implementation handles only little-endian platforms (in case of big-endian data must be swapped)
void vl53l9_calib_parse_data(uint8_t *buffer, vl53l9_calib_data_t *p_data) {

    uint8_t data8;
    uint16_t data16;
    uint8_t data8_masked;

    if ((buffer == NULL) || (p_data == NULL)) {
        return; // TODO: return internal error
    }

    for (uint8_t i = 0; i < DSS_COEFFS_NB; i++) {
        data16 = *((uint16_t *)(buffer + DSS_SHORT_EFF_SPAD(i)));
        p_data->dss_short_effective_spad[i] = (float_t)data16 / 128.0f;
        data16 = *((uint16_t *)(buffer + DSS_LONG_EFF_SPAD(i)));
        p_data->dss_long_effective_spad[i] = (float_t)data16 / 128.0f;
    }

    p_data->global_offset = *((int16_t *)(buffer + GLOBAL_DIST_OFFSET));

    // S6.0
    // read distance offsets over 3 blocks and realign data taking into account the 6-bit signed format
    // i = buffer - j = p_data - k = dist_offsets_pos/size
    const size_t dist_offsets_pos[3] = { DIST_OFFSET_0_945, DIST_OFFSET_1_315, DIST_OFFSET_2_441 };
    const size_t dist_offsets_size[3] = { 945, 315, 441 };
    size_t j = 0;
    for (size_t k = 0; k < 3u; k++) {
        // NOTE: we process 3 bytes at a time (24 bits) that store 4 distance offsets (4 x 6 bits = 24 bits)
        size_t start = dist_offsets_pos[k];
        size_t end = dist_offsets_pos[k] + dist_offsets_size[k];
        for (size_t i = start; i < end; i += 3u) {
            p_data->distance_offset[j] = compute_distance_offset(buffer, i, 0);
            p_data->distance_offset[j + 1u] = compute_distance_offset(buffer, i, 1u);
            p_data->distance_offset[j + 2u] = compute_distance_offset(buffer, i, 2u);
            p_data->distance_offset[j + 3u] = compute_distance_offset(buffer, i, 3u);
            j += 4u;
        }
    }

    // S2.0
    data8 = *((uint8_t *)(buffer + OPTICAL_OFFSET_X));
    if (data8 == 3u) {
        p_data->optical_offset_x = -1;
    } else {
        p_data->optical_offset_x = (int8_t)data8;
    }

    // S2.0
    data8 = *((uint8_t *)(buffer + OPTICAL_OFFSET_Y));
    if (data8 == 3u) {
        p_data->optical_offset_y = -1;
    } else {
        p_data->optical_offset_y = (int8_t)data8;
    }

    // S2.1
    data8 = *((uint8_t *)(buffer + RESIDUAL_OFFSET_X));
    data8_masked = data8 & 0x3u;
    p_data->residual_offset_x = (float_t)data8_masked / 2.0f;
    if ((data8 & 0x4u) == 4u) {
        p_data->residual_offset_x -= 2.0f;
    }

    // S2.1
    data8 = *((uint8_t *)(buffer + RESIDUAL_OFFSET_Y));
    data8_masked = data8 & 0x3u;
    p_data->residual_offset_y = (float_t)data8_masked / 2.0f;
    if ((data8 & 0x4u) == 4u) {
        p_data->residual_offset_y -= 2.0f;
    }

    // U1.7
    data8 = *((uint8_t *)(buffer + RAD2PERP_FOV_GAIN));
    data8_masked = data8 & 0x7fu;
    if (data8 & (1u << 7u)) {
        p_data->rad2perp_fov_gain = 1.0f + ((float_t)data8_masked / 128.0f);
    } else {
        p_data->rad2perp_fov_gain = ((float_t)data8_masked / 128.0f);
    }

    for (uint16_t i = 0; i < AMP_COEFFS_NB; i++) {
        p_data->amplitude_coeffs[i] = *((uint8_t *)(buffer + CAL_AMP_COEFF + i));
    }

    data8 = *((uint8_t *)(buffer + CAL_AMP_SCALER));
    p_data->amplitude_scaler = data8;

    data16 = *((uint16_t *)(buffer + CAL_AMP_DISTANCE));
    p_data->amplitude_distance = data16;

    data16 = *((uint16_t *)(buffer + CAL_AMP_EXPO));
    p_data->amplitude_exposure = data16;

    data8 = *((uint8_t *)(buffer + CAL_AMP_REFLECTANCE));
    p_data->amplitude_reflectance = data8;
}

void vl53l9_calib_default_apply(vl53l9_calib_data_t *calib) {

    if (calib == NULL) {
        return;
    }

    const int8_t _distance_offset_default[54 * 42] = {
        1,  -3, 3,  4,  2,  2,  5,  0,  -1, 0,  -1, -2, 0,  2,  1,  -2, 0,  -3, 0,  -1, 6,  5,  2,  2,  2,  -2, 1,  2,
        3,  4,  1,  2,  2,  3,  2,  3,  2,  1,  -1, 2,  -1, 0,  -2, -3, 0,  -1, 0,  2,  2,  -1, -1, -3, -2, -1, -4, -2,
        -2, -4, -5, -4, -3, -2, 1,  2,  -3, -1, -1, -1, -2, 2,  1,  4,  2,  -3, -3, 0,  1,  1,  4,  -1, 0,  -4, -5, -3,
        -2, 1,  -2, -2, -2, 0,  0,  -1, -4, -2, -3, -5, -1, -1, 1,  -3, -2, -4, -6, -3, -1, 2,  -1, -2, -4, 1,  -1, 2,
        3,  1,  -2, 0,  -1, -1, -2, 1,  2,  1,  1,  -3, -4, -1, -1, 2,  1,  -1, 2,  1,  4,  1,  -2, -1, -3, -2, -2, 2,
        1,  -2, -5, -2, -2, 0,  1,  4,  3,  1,  0,  1,  0,  4,  3,  2,  3,  1,  2,  0,  3,  5,  4,  1,  2,  -3, 2,  3,
        0,  1,  2,  0,  2,  1,  5,  0,  -3, -1, -3, -2, -1, 1,  0,  -1, -4, -3, -3, -2, 2,  6,  -1, 0,  0,  0,  0,  1,
        5,  0,  1,  1,  1,  4,  2,  4,  1,  4,  4,  0,  2,  -1, 0,  0,  -1, 0,  -1, 0,  1,  -3, -2, -4, -1, -3, -4, -2,
        -1, -2, -7, -2, -5, -3, 0,  4,  -1, 0,  1,  -1, 0,  0,  5,  2,  4,  2,  -1, 2,  1,  6,  0,  1,  1,  -2, -1, -2,
        -2, 0,  -1, 0,  0,  1,  2,  -2, -6, -3, -4, -5, -4, 0,  -3, -3, -5, -4, -4, -3, 1,  5,  1,  0,  0,  1,  0,  -1,
        4,  0,  1,  3,  2,  1,  -1, 5,  5,  -2, 0,  -1, -1, -1, -1, -1, -2, -1, -2, -1, 1,  -1, -2, -3, -6, -6, -4, -2,
        0,  -4, -5, -5, -7, -4, -4, 3,  0,  -2, 0,  2,  0,  2,  0,  4,  -2, 1,  0,  1,  1,  2,  3,  2,  3,  -3, 0,  -1,
        0,  -3, -2, -1, -2, -1, 0,  -2, -3, -3, -5, -2, -3, 0,  1,  -4, -7, -4, -2, -4, -1, 3,  -2, 0,  -1, -1, -2, 3,
        4,  3,  1,  1,  0,  -1, 1,  3,  4,  0,  -2, 1,  0,  3,  -3, -2, 0,  -1, 2,  1,  3,  -1, -4, -3, -6, -3, -2, 1,
        2,  -4, -5, -3, -4, -2, -1, 4,  1,  2,  1,  0,  -1, 4,  3,  3,  1,  1,  2,  2,  0,  3,  3,  2,  1,  0,  1,  0,
        -1, 0,  -3, -4, 0,  2,  4,  0,  -2, -2, -2, -1, -1, 1,  2,  -3, -1, -3, -3, 0,  2,  3,  3,  2,  -2, 2,  0,  2,
        3,  1,  2,  2,  1,  0,  2,  4,  5,  2,  1,  1,  1,  3,  2,  1,  1,  0,  0,  0,  2,  1,  -3, -2, -2, -4, -1, 2,
        -1, -2, -1, -1, -2, 3,  4,  6,  2,  3,  1,  1,  -1, 2,  5,  3,  1,  2,  -3, 2,  2,  5,  7,  2,  2,  0,  1,  2,
        -1, 1,  -1, 0,  0,  0,  4,  -2, -4, -4, -1, -2, -3, -3, 2,  -3, -6, -3, -5, -1, 1,  6,  2,  1,  0,  -3, 0,  1,
        4,  2,  2,  2,  -1, 0,  -1, 3,  3,  4,  2,  2,  2,  4,  -1, -2, -1, -3, 1,  -2, 2,  -2, -4, -3, -2, -4, -2, -1,
        0,  -3, -5, -5, -4, -1, 0,  4,  -1, 0,  0,  -2, -1, 1,  2,  1,  -2, 1,  1,  0,  -1, 5,  3,  3,  0,  0,  -2, 3,
        -3, -3, -1, -3, 0,  0,  1,  -3, -6, -4, -6, -4, -3, 0,  1,  -3, -2, -3, -1, -3, -2, 1,  -2, -1, -1, 0,  -1, 3,
        1,  3,  -1, -1, -1, 1,  0,  4,  3,  1,  1,  -2, 0,  1,  1,  -2, -1, 0,  -1, -1, 4,  -2, -2, -5, -4, -2, -2, -1,
        3,  -3, -6, -3, -4, -3, 2,  2,  0,  0,  -1, -2, 0,  2,  1,  2,  1,  0,  -1, 1,  1,  3,  4,  2,  0,  1,  -1, -1,
        -1, -3, -1, -3, -3, 1,  1,  -3, -6, -6, -3, -3, -1, 1,  2,  -3, -4, -1, -5, -3, 1,  3,  -1, 0,  1,  -2, 1,  0,
        6,  2,  -1, 0,  -2, -2, -1, 3,  5,  1,  1,  -4, 1,  3,  -2, -1, -2, 1,  1,  2,  1,  -4, -4, -5, 2,  -3, -2, 3,
        -1, -1, -6, -2, -2, -3, 3,  3,  -1, 0,  0,  0,  1,  1,  4,  3,  0,  4,  -1, -4, -2, 5,  5,  4,  2,  -2, -1, 2,
        1,  -1, 1,  0,  0,  2,  2,  0,  1,  -2, 0,  0,  2,  2,  2,  0,  1,  0,  -2, 1,  5,  7,  1,  0,  3,  2,  1,  2,
        5,  5,  4,  2,  0,  3,  2,  5,  7,  2,  4,  3,  3,  6,  -1, -2, 1,  0,  1,  0,  2,  -1, -3, -3, -4, -1, 0,  0,
        2,  -1, -3, -4, -1, -1, 2,  3,  2,  0,  -2, 2,  0,  2,  5,  1,  1,  0,  0,  2,  2,  3,  5,  2,  -1, 1,  0,  4,
        -1, -4, 1,  -2, 1,  1,  4,  -2, -3, 0,  -1, -4, -2, 0,  3,  -4, -5, -1, -4, -2, 0,  2,  -1, -1, -3, -2, -2, 3,
        1,  -1, -3, -2, 2,  -1, 2,  2,  3,  3,  -1, 2,  -4, 1,  -3, -1, -1, 0,  -2, 0,  2,  -4, -2, -4, -4, -2, -1, -2,
        2,  -3, -2, -2, -4, 1,  -1, 0,  3,  1,  -2, -3, -4, 1,  3,  -2, 0,  0,  -2, -1, 1,  4,  2,  -2, -1, -1, 0,  2,
        -3, -3, -3, -3, -2, 0,  3,  -3, -5, -5, -2, -2, 0,  2,  -2, -2, -2, -2, -3, -4, -2, 3,  -2, -2, -2, -2, -3, 0,
        5,  -1, 2,  -1, -2, 0,  -1, 2,  2,  -1, -3, -3, 0,  2,  -2, -1, -2, -2, -2, 0,  2,  -3, -6, -4, -5, -4, -5, 3,
        1,  -1, -6, -4, -5, -4, 0,  2,  0,  -1, -1, -1, 0,  0,  4,  4,  0,  -2, -3, 1,  1,  2,  2,  1,  -2, -1, 0,  0,
        -3, -1, -2, -2, 0,  0,  4,  -3, -3, -1, -2, -2, -1, 2,  6,  0,  -4, -1, -4, -1, 2,  3,  0,  -1, 1,  -2, -1, 3,
        2,  4,  -2, 2,  -1, 0,  1,  5,  4,  2,  2,  -2, -1, 3,  -1, 2,  0,  0,  1,  1,  3,  1,  -1, 0,  -1, 1,  1,  5,
        1,  -2, -1, 0,  -2, 1,  3,  6,  4,  -1, 1,  0,  2,  2,  5,  2,  4,  0,  4,  1,  0,  3,  6,  4,  2,  3,  1,  5,
        4,  1,  2,  -1, 1,  2,  1,  0,  -2, 0,  -2, -1, 1,  0,  5,  -1, -1, 0,  -2, 3,  4,  5,  2,  -1, 0,  1,  -1, 5,
        2,  3,  1,  1,  2,  -1, 2,  4,  5,  1,  1,  1,  0,  1,  0,  -3, 0,  2,  -1, 0,  3,  -1, -4, -1, -3, -2, 0,  2,
        2,  -1, -2, -5, -2, -1, 0,  3,  1,  1,  -4, 0,  -2, 1,  3,  2,  1,  2,  -2, -1, 0,  3,  3,  1,  1,  -4, 0,  1,
        0,  -3, -2, -1, 1,  0,  2,  -2, -6, -4, -3, -3, -5, 2,  2,  -4, -2, -4, -4, -5, 1,  2,  1,  1,  -4, -3, -5, 0,
        4,  2,  0,  2,  -3, -2, -3, 2,  3,  1,  1,  1,  -2, 0,  0,  -1, -2, 3,  0,  1,  2,  -2, -3, -2, -1, -1, -3, 1,
        -1, 0,  -2, -3, -3, -4, 1,  6,  -2, -1, 0,  -1, 0,  1,  3,  3,  -1, 2,  -3, 1,  0,  4,  2,  -1, 0,  0,  0,  1,
        -1, -3, -2, 0,  -1, 0,  3,  -3, -2, -4, -5, -1, -2, 1,  2,  -3, -6, -4, -5, -4, 2,  5,  -1, 0,  -4, -1, -1, 1,
        2,  1,  -1, -1, -2, -1, -1, 2,  4,  0,  -1, -2, -1, 1,  1,  -1, 0,  0,  -1, 0,  2,  1,  -5, -3, -7, -4, -1, 2,
        0,  -5, -3, -5, -2, 1,  1,  2,  -1, 0,  -2, -2, -2, 0,  3,  2,  -1, -3, -1, -1, -2, 3,  2,  1,  2,  -1, -1, 1,
        2,  0,  1,  -2, 3,  2,  1,  -1, -4, -3, -1, -2, 2,  1,  2,  -4, -3, -3, -1, -2, 3,  5,  1,  1,  0,  1,  0,  2,
        7,  2,  2,  1,  2,  0,  0,  3,  4,  3,  2,  2,  1,  3,  3,  1,  1,  1,  2,  2,  6,  -1, -3, -2, -1, -2, 2,  4,
        5,  0,  -3, -2, -1, 1,  2,  3,  0,  -1, 1,  2,  -2, 1,  6,  3,  2,  1,  -1, 0,  0,  6,  6,  2,  2,  0,  3,  3,
        0,  -2, -1, 1,  2,  0,  3,  -2, -3, -2, -2, 0,  -1, -1, 2,  -3, -6, -5, -3, -2, 2,  4,  0,  0,  0,  -5, 0,  3,
        4,  4,  -3, 3,  -1, 2,  0,  2,  4,  0,  0,  -1, -1, 3,  0,  -1, 2,  -1, 1,  2,  3,  -3, -3, -5, -3, -2, -2, -1,
        3,  -5, -5, -4, -3, -2, 2,  3,  -2, 1,  0,  0,  -2, 2,  5,  1,  0,  1,  -2, -2, -1, 4,  3,  2,  0,  -1, 1,  2,
        -2, -2, -1, -1, -2, 3,  5,  -1, -3, -3, -7, -3, 0,  0,  1,  -4, -4, -4, -4, -1, 2,  3,  -2, 1,  -1, -1, -2, 3,
        4,  0,  0,  -1, -1, 0,  0,  2,  4,  1,  1,  -2, 1,  2,  -1, -3, 0,  -4, -1, -1, 3,  -1, -4, -3, -2, -4, 0,  0,
        5,  -4, -5, -1, -4, 1,  2,  4,  0,  0,  -2, 0,  1,  2,  3,  1,  1,  -3, -1, 0,  0,  1,  1,  2,  -1, -2, 2,  3,
        1,  -1, 0,  0,  1,  2,  2,  -2, -5, -2, -4, -4, -1, -1, 1,  -4, -4, -4, -4, 0,  2,  6,  2,  1,  -2, -1, -3, 1,
        2,  -1, 0,  -1, 0,  -2, 0,  2,  3,  0,  1,  -2, 0,  2,  2,  0,  3,  2,  -1, -1, 2,  0,  -3, -6, -2, 0,  -1, 1,
        0,  -3, -6, -3, -3, -4, 0,  5,  0,  -2, -1, -2, 0,  -1, 5,  4,  -2, -1, -2, 0,  2,  4,  3,  1,  2,  0,  2,  4,
        4,  3,  3,  3,  3,  3,  5,  1,  -2, 2,  -1, 1,  0,  2,  2,  1,  -3, 0,  0,  -3, 4,  5,  1,  2,  3,  0,  3,  3,
        5,  4,  3,  3,  0,  1,  2,  4,  7,  6,  5,  2,  1,  5,  5,  1,  3,  2,  3,  4,  4,  -1, -3, -2, -4, 0,  -2, 2,
        1,  -2, -2, -4, -3, -2, 2,  4,  1,  3,  0,  -1, 1,  2,  6,  4,  3,  1,  0,  0,  2,  3,  5,  2,  2,  4,  1,  4,
        2,  0,  1,  1,  4,  4,  4,  1,  -4, -1, -2, -4, 1,  2,  2,  -4, -3, -6, -4, -2, -3, 6,  1,  1,  0,  2,  -2, 1,
        5,  2,  2,  -1, -1, 1,  2,  2,  6,  2,  0,  2,  1,  4,  2,  3,  0,  1,  6,  3,  5,  2,  -5, -2, -3, -1, -1, -2,
        0,  -4, -4, -3, -4, -2, 1,  4,  2,  2,  -2, -2, 0,  3,  4,  3,  -1, 0,  1,  0,  -1, 4,  5,  4,  2,  1,  -3, 0,
        3,  2,  1,  2,  1,  3,  2,  -1, -3, -3, -2, -2, -1, 0,  -5, -1, -5, -2, -4, -5, -1, 6,  2,  0,  0,  -2, 0,  1,
        5,  3,  0,  0,  -2, -1, 1,  3,  2,  -1, 0,  1,  1,  2,  2,  4,  1,  2,  4,  3,  6,  1,  0,  -3, -2, -2, 1,  3,
        -2, -2, -3, -6, -3, -4, 1,  7,  1,  0,  1,  -1, 1,  2,  2,  3,  0,  1,  -1, 1,  2,  2,  5,  1,  0,  1,  -3, 4,
        6,  1,  2,  4,  4,  4,  4,  0,  0,  -1, -3, -2, 0,  0,  2,  -2, -2, -3, -4, -1, 3,  6,  1,  0,  0,  -1, -1, 4,
        3,  2,  1,  0,  1,  -1, 3,  2,  5,  2,  3,  -3, 2,  2,  6,  6,  8,  3,  6,  4,  5,  1,  -2, 2,  0,  0,  1,  2,
        2,  -1, -2, 0,  -4, -1, 4,  8,  0,  2,  1,  1,  1,  4,  6,  3,  4,  4,  2,  3,  2,  5,  5,  2,  2,  0,  0,  3,
        8,  5,  5,  6,  7,  6,  5,  5,  1,  2,  -1, 1,  3,  2,  4,  -1, 1,  1,  -1, 2,  5,  6,  4,  4,  0,  4,  0,  2,
        6,  2,  2,  1,  4,  2,  2,  5,  5,  5,  0,  2,  2,  7,  7,  5,  6,  5,  3,  5,  5,  1,  0,  0,  2,  -1, 2,  3,
        2,  -4, -3, -3, -1, -2, 2,  6,  2,  1,  0,  -1, -1, 2,  4,  4,  0,  3,  -1, 0,  1,  4,  4,  3,  -1, 2,  -3, 0,
        7,  5,  3,  5,  3,  6,  8,  1,  0,  0,  1,  -1, 1,  4,  3,  -1, -1, -3, 0,  -2, 2,  6,  1,  0,  0,  -1, -1, 2,
        3,  4,  -1, 2,  0,  0,  2,  6,  6,  1,  -2, -4, -1, 1,  7,  6,  7,  8,  3,  4,  7,  3,  0,  0,  1,  1,  1,  4,
        4,  2,  -1, 0,  -1, -1, 4,  8,  2,  0,  -3, -1, 0,  1,  7,  3,  2,  0,  -3, -1, -3, 0,  4,  1,  0,  -3, -2, 1,
        6,  4,  5,  8,  7,  6,  8,  3,  -1, 1,  0,  3,  2,  2,  4,  -1, 0,  -4, 1,  2,  1,  8,  0,  1,  -1, -1, -1, 2,
        2,  3,  1,  -2, -2, -1, -3, 0,  2,  0,  -1, -2, -2, 1,  9,  6,  8,  9,  7,  8,  7,  3,  3,  5,  4,  5,  4,  5,
        7,  1,  1,  0,  0,  2,  7,  8,  3,  3,  1,  2,  3,  1,  4,  3,  3,  0,  3,  -1, 0,  1,  4,  1,  1,  2,  5,  0
    };

    const uint8_t _amplitude_coeffs_default[35] = { 90,  103, 111, 114, 99,  107, 131, 145, 144, 119, 123, 156,
                                                    178, 179, 139, 127, 164, 191, 181, 141, 119, 151, 173, 170,
                                                    133, 103, 122, 135, 135, 114, 88,  101, 107, 112, 96 };

    calib->global_offset = -2;
    (void)memcpy(calib->distance_offset, _distance_offset_default, sizeof(calib->distance_offset));
    calib->optical_offset_x = 0;
    calib->optical_offset_y = 0;
    calib->residual_offset_x = -0.5f;
    calib->residual_offset_y = -0.5f;
    calib->rad2perp_fov_gain = 1.0f;
    (void)memcpy(calib->amplitude_coeffs, _amplitude_coeffs_default, sizeof(calib->amplitude_coeffs));
    calib->amplitude_scaler = 18;
    calib->amplitude_distance = 400;
    calib->amplitude_exposure = 33884;
    calib->amplitude_reflectance = 3;

    const float_t _dss_short_effective_spad[DSS_COEFFS_NB] = { 0.015f, 0.16f, 0.106f, 0.22f, 3.0f,
                                                               6.0f,   10.0f, 0.0f,   0.0f,  0.0f };
    const float_t _dss_long_effective_spad[DSS_COEFFS_NB] = { 0.015f, 0.16f, 0.106f, 0.22f, 3.0f,
                                                              6.0f,   10.0f, 0.0f,   0.0f,  0.0f };
    (void)memcpy(calib->dss_short_effective_spad, _dss_short_effective_spad, sizeof(calib->dss_short_effective_spad));
    (void)memcpy(calib->dss_long_effective_spad, _dss_long_effective_spad, sizeof(calib->dss_long_effective_spad));
}

int32_t compute_calibration_maps(const vl53l9_calib_data_t *calib, vl53l9_buffer_t *buffers, uint16_t binning,
                                 uint32_t width, uint32_t height) {
    int32_t ret = EXIT_SUCCESS;
    const uint32_t calib_map_size = 54u * 42u;
    const uint32_t size = width * height;

    // offset map
    // NOTE: offset map should match input frame size assuming that crop is done at the end of the pipe
    // reorder calibration map (from columns by columns to rows by rows) and convert to float
    float_t reordered_offset_map[54u * 42u] = { 0 };
    for (uint32_t i = 0u; i < 54u; i++) {
        for (uint32_t j = 0u; j < 42u; j++) {
            reordered_offset_map[(54u * j) + i] =
                (float_t)calib->distance_offset[(42u * i) + j] + (float_t)calib->global_offset;
        }
    }

    float_t *offset_map = get_buffer_f32(&buffers[BUFFER_ID_OFFSET_MAP], size);
    CHECK_ALLOC(offset_map);

    // skip bicubic resize if the frame size is the same as the calibration map (nominal binning x2)
    if ((width == 54u) && (height == 42u)) {
        (void)memcpy(offset_map, reordered_offset_map, calib_map_size * sizeof(float_t));
    } else {
        const float_t bicubic_coeff = -0.75f;
        (void)vl53l9_algo_ratenorm_bicubic_resize(reordered_offset_map, offset_map, 54, 42, width, height,
                                                  bicubic_coeff);
    }

    // compute rad2perp coeff map
    radial_to_perp_params_t r2p_params = { 0 };
    vl53l9_algo_radial_to_perp_init_default_params(&r2p_params);
    r2p_params.residual_offset_x = calib->residual_offset_x;
    r2p_params.residual_offset_y = calib->residual_offset_y;
    r2p_params.max_distance = MAX_DISTANCE_PRECISION;
    r2p_params.parallax_correction = false;

    float_t *r2p_1mm_map = get_buffer_f32(&buffers[BUFFER_ID_R2P_1MM_INPUT], size);
    CHECK_ALLOC(r2p_1mm_map);

    for (uint32_t i = 0u; i < (width * height); i++) {
        r2p_1mm_map[i] = 1.0f;
    }

    float_t *r2p_coeff_map = get_buffer_f32(&buffers[BUFFER_ID_R2P_COEFF_MAP], size);
    CHECK_ALLOC(r2p_coeff_map);

    ret = vl53l9_algo_radial_to_perp(/* input */
                                     r2p_1mm_map,

                                     /* output */
                                     r2p_coeff_map, NULL, NULL, NULL,

                                     /* parameters */
                                     &r2p_params, width, height, binning);

    if ((bool)ret) {
        DEBUG_PRINT("Failed to compute radial to perpendicular map");
        return MEDIA_ERROR_UNKNOWN;
    }

    // compute ratenorm maps
    ratenorm_params_t ratenorm_params = { 0 };
    vl53l9_algo_ratenorm_init_default_params(&ratenorm_params);
    ratenorm_params.fast_mode = true;
    ratenorm_params.ref_scaler = calib->amplitude_scaler;
    ratenorm_params.ref_distance = calib->amplitude_distance;
    ratenorm_params.ref_reflectance = calib->amplitude_reflectance;
    ratenorm_params.ref_expo = calib->amplitude_exposure;

    // NOTE: amplitude_coeffs from calib are not reordered since only the max value is needed
    // TODO: temporary workaround to convert amplitude coeffs to float (to be removed when algo signature is updated)
    float_t reference_coeffs[AMP_COEFFS_NB];
    for (uint32_t i = 0u; i < AMP_COEFFS_NB; i++) {
        reference_coeffs[i] = (float_t)calib->amplitude_coeffs[i];
    }

    float_t *ref_amp_no_expo = get_buffer_f32(&buffers[BUFFER_ID_REF_AMP_NO_EXPO], size);
    float_t *ref_amp_rad_no_expo = get_buffer_f32(&buffers[BUFFER_ID_REF_AMP_RAD_NO_EXPO], size);
    float_t *coeff_norm_no_expo = get_buffer_f32(&buffers[BUFFER_ID_COEFF_NORM_NO_EXPO], size);

    CHECK_ALLOC(ref_amp_no_expo);
    CHECK_ALLOC(ref_amp_rad_no_expo);
    CHECK_ALLOC(coeff_norm_no_expo);

    ret = vl53l9_algo_ratenorm_compute_norm_maps(/* input */
                                                 reference_coeffs, r2p_coeff_map,

                                                 /* output */
                                                 ref_amp_no_expo, ref_amp_rad_no_expo, coeff_norm_no_expo,

                                                 /* parameters */
                                                 &ratenorm_params, width, height, binning);

    if ((bool)ret) {
        DEBUG_PRINT("Failed to compute ratenorm maps");
        return MEDIA_ERROR_UNKNOWN;
    }

    // free temporary buffers memory
    free_buffer(&buffers[BUFFER_ID_R2P_1MM_INPUT]);

    return MEDIA_ERROR_NONE;
}

/* private functions */

/**
 * @brief Compute distance offset from buffer
 * @param p_buffer OTP buffer to extract data from
 * @param index Index of the OTP buffer to start from
 * @param pos Position of the requested offset starting from index (0 to 3 since handled 4 by 4)
 *
 * @return The computed distance offset
 */
int8_t compute_distance_offset(uint8_t *p_buffer, size_t index, uint8_t pos) {

    uint8_t value;

    switch (pos) {
    case 0:
        value = p_buffer[index] & 0x3Fu;
        break;
    case 1:
        value = ((p_buffer[index] & 0xC0u) >> 6u) | ((p_buffer[index + 1u] & 0x0Fu) << 2u);
        break;
    case 2:
        value = ((p_buffer[index + 1u] & 0xF0u) >> 4u) | ((p_buffer[index + 2u] & 0x03u) << 4u);
        break;
    case 3:
        value = (p_buffer[index + 2u] & 0xFCu) >> 2u;
        break;
    default:
        value = 0; // execution should not reach here
        break;
    }

    // convert to signed value if sign bit is set
    if (value & 0x20u) {
        value = (value & 0x1Fu) - 32u;
        return (int8_t)(value);
    } else {
        return (int8_t)(value);
    }
}
