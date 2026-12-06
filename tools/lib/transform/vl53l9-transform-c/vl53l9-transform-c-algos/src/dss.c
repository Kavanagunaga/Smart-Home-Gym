/**
 ******************************************************************************
 * @file    dss.c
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

#include "dss.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifndef EINVAL
#define EINVAL 22
#endif

#define CHECK_ERRNO_FAIL(expression) \
    errno = 0;                       \
    expression;                      \
    if ((bool)errno)                 \
    return EXIT_FAILURE

typedef int32_t i32;
typedef uint8_t u8;
typedef uint32_t u32;

typedef float_t f32;

static i32 py_mod(i32 a, i32 b) {
    return ((a % b) + b) % b;
}

void vl53l9_algo_dss_init_default_params(dss_params_t *params) {
    const f32 lut[] = { 0.015f, 0.16f, 0.106f, 0.22f, 3.0f, 6.0f, 10.0f, 0.0f, 0.0f, 0.0f };
    memcpy(params->dss_lut, lut, sizeof(lut));
    params->optical_offset_x = 0;
    params->optical_offset_y = 0;
    params->dss_mode = 1u;
    params->binning = 2u;
}

u8 vl53l9_algo_get_single_dss_key(const u8 *dss_in, const dss_params_t *params, u32 width, u32 line, u32 column,
                                  u8 default_lut_key) {
    if ((params == NULL) && (column > (width - (u32)1u))) {
        errno = EINVAL;
        return (u8)0u;
    }

    if ((params->dss_mode != 0u) && (dss_in == NULL)) {
        errno = EINVAL;
        return (u8)0u;
    }

    const u32 i = (line * width) + column;

    if (params->dss_mode == 0u) {
        return default_lut_key;
    } else {
        if (params->binning == 1u) {
            return dss_in[((line / 2u) * (width / 2u)) + (column / 2u)];
        } else {
            return dss_in[i];
        }
    }
}

float_t vl53l9_algo_get_single_effective_spads(u8 dss_key, const dss_params_t *params, u32 line, u32 column) {
    if ((params == NULL) || (dss_key > (u8)9u)) {
        errno = EINVAL;
        return 0.0f;
    }

    if (params->binning == 1u) {
        const f32 dss_table[10][2][2] = {
            { { 0.015f, 0.0f }, { 0.0f, 0.0f } },       { { 0.053f, 0.043f }, { 0.053f, 0.0f } },
            { { 0.096f, 0.0f }, { 0.0f, 0.0f } },       { { 0.0f, 0.0f }, { 0.217f, 0.0f } },
            { { 1.0f, 1.0f }, { 1.0f, 0.0f } },         { { 0.0f, 2.0f }, { 2.0f, 2.0f } },
            { { 1.0f, 3.0f }, { 3.0f, 3.0f } },         { { 0.015f, 0.043f }, { 0.053f, 0.217f } },
            { { 0.043f, 0.043f }, { 0.053f, 0.217f } }, { { 1.0f, 1.0f }, { 1.0f, 1.0f } }
        };

        const u32 iy = (u32)py_mod((i32)line + params->optical_offset_y, (i32)2);
        const u32 ix = (u32)py_mod((i32)column + params->optical_offset_x, (i32)2);
        return dss_table[dss_key][iy][ix];
    } else {
        return params->dss_lut[dss_key] * (f32)params->binning * (f32)params->binning * 0.25f;
    }
}

int32_t vl53l9_algo_dss(const u8 *dss_in,

                        u8 *dss_out, float_t *effective_spads, float_t *max_spad,

                        const dss_params_t *params, u32 width, u32 height, u8 default_lut_key) {
    // input is not needed when dss_mode is set to 0
    if ((params->dss_mode != 0u) && (dss_in == NULL)) {
        errno = EINVAL;
        return EXIT_FAILURE;
    }

    // this algo needs at least one output to be populated
    if ((dss_out == NULL) && (effective_spads == NULL) && (max_spad == NULL)) {
        errno = EINVAL;
        return EXIT_FAILURE;
    }

    if ((dss_out != NULL) || (effective_spads != NULL)) {
        for (u32 y = 0u; (y < height); ++y) {
            for (u32 x = 0u; (x < width); ++x) {
                const u32 i = (y * width) + x;

                CHECK_ERRNO_FAIL(u8 dss_out_tmp =
                                     vl53l9_algo_get_single_dss_key(dss_in, params, width, y, x, default_lut_key));
                if (dss_out != NULL) {
                    dss_out[i] = dss_out_tmp;
                }

                if (effective_spads != NULL) {
                    CHECK_ERRNO_FAIL(effective_spads[i] =
                                         vl53l9_algo_get_single_effective_spads(dss_out_tmp, params, y, x));
                }
            }
        }
    }

    if (max_spad != NULL) {
        if (params->binning == 1u) {
            *max_spad = 3.0f;
        } else {
            *max_spad = 0.0f;
            for (u32 i = 0u; i < 10u; ++i) {
                if (params->dss_lut[i] > *max_spad) {
                    *max_spad = params->dss_lut[i];
                }
            }
            *max_spad *= (f32)params->binning * (f32)params->binning / 4.0f;
        }
    }

    return EXIT_SUCCESS;
}
