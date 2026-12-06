/**
 ******************************************************************************
 * @file    vl53l9_utils.c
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

#include "vl53l9_utils.h"
#include "vl53l9.h"
#include <string.h>

#define USEC_PER_SEC           (1000000U)
#define FPS_TO_FRAME_PERIOD(x) ((uint32_t)((1 / (float)x) * USEC_PER_SEC))

typedef struct {
    uint8_t _binning;
    uint16_t _width;
    uint16_t _height;
} _resolution_lut_t;

vl53l9_profile_t g_ranging_profiles[VL53L9_NB_USECASES] = {
    {
        .id = VL53L9_USECASE_AR_RANGE,
        .sync = VL53L9_SYNC_AUTONOMOUS,
        .power = VL53L9_POWER_REGULAR,
        .context = VL53L9_CONTEXT_LONG,
        .frame_period_us = FPS_TO_FRAME_PERIOD(30),
        .binning = 2,
        .exposure_ms = 8,
        .dss = VL53L9_DSS_LONG,
        .dss_default_index = 3,
    },
    {
        .id = VL53L9_USECASE_AR_PRECISION,
        .sync = VL53L9_SYNC_AUTONOMOUS,
        .power = VL53L9_POWER_ULTRA_LOW,
        .context = VL53L9_CONTEXT_SHORT,
        .frame_period_us = FPS_TO_FRAME_PERIOD(30),
        .binning = 2,
        .exposure_ms = 10,
        .dss = VL53L9_DSS_SHORT,
        .dss_default_index = 3,

    },
    {
        .id = VL53L9_USECASE_AF_RANGE,
        .sync = VL53L9_SYNC_AUTONOMOUS,
        .power = VL53L9_POWER_LOW,
        .context = VL53L9_CONTEXT_LONG,
        .frame_period_us = FPS_TO_FRAME_PERIOD(30),
        .binning = 4,
        .exposure_ms = 4,
        .dss = VL53L9_DSS_LONG,
        .dss_default_index = 3,
    },
    {
        .id = VL53L9_USECASE_AF,
        .sync = VL53L9_SYNC_AUTONOMOUS,
        .power = VL53L9_POWER_ULTRA_LOW,
        .context = VL53L9_CONTEXT_SHORT,
        .frame_period_us = FPS_TO_FRAME_PERIOD(30),
        .binning = 4,
        .exposure_ms = 5,
        .dss = VL53L9_DSS_SHORT,
        .dss_default_index = 3,
    },
};

vl53l9_profile_t *vl53l9_utils_get_profile(vl53l9_usecase_t usecase_id) {
    for (uint8_t i = 0; i < VL53L9_NB_USECASES; i++) {
        if (g_ranging_profiles[i].id == usecase_id) {
            return &g_ranging_profiles[i];
        }
    }
    return NULL;
}

int vl53l9_utils_set_profile(vl53l9_device_t *p_dev, vl53l9_profile_t *p_profile) {
    int ret;

    if ((p_dev == NULL) || (p_profile == NULL)) {
        return -1;
    }

    ret = vl53l9_set_sync_mode(p_dev, p_profile->sync);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_power_mode(p_dev, p_profile->power);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_frame_period(p_dev, p_profile->frame_period_us);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_context(p_dev, p_profile->context);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_binning(p_dev, p_profile->context, p_profile->binning);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_exposure(p_dev, p_profile->context, p_profile->exposure_ms);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_dss(p_dev, p_profile->context, p_profile->dss);
    if (ret) {
        return ret;
    }

    ret = vl53l9_set_dss_default_index(p_dev, p_profile->dss_default_index);
    if (ret) {
        return ret;
    }

    return 0;
}

int vl53l9_utils_get_frame_resolution(uint8_t binning, uint16_t *p_width, uint16_t *p_height) {

    static const _resolution_lut_t lut[] = { { 2, 54, 42 }, { 4, 24, 20 }, { 6, 18, 14 },
                                             { 8, 12, 10 }, { 12, 8, 6 },  { 24, 4, 4 } };

    if ((p_width == NULL) || (p_height == NULL)) {
        return -1;
    }

    for (uint8_t i = 0; i < (sizeof(lut) / sizeof(lut[0])); i++) {
        if (lut[i]._binning == binning) {
            *p_width = lut[i]._width;
            *p_height = lut[i]._height;
            return 0;
        }
    }
    return -1;
}

int vl53l9_utils_get_i3c_resolution(uint8_t binning, vl53l9_dss_mode_t dss, uint16_t *p_width, uint16_t *p_height) {

    const uint8_t lut_size = 6; /* number of entries in the LUT */

    static const _resolution_lut_t lut_dss[] = { { 2, 14842, 1 }, { 4, 3844, 1 }, { 6, 1738, 1 },
                                                 { 8, 880, 1 },   { 12, 516, 1 }, { 24, 204, 1 } };

    static const _resolution_lut_t lut_no_dss[] = { { 2, 13708, 1 }, { 4, 3556, 1 }, { 6, 1612, 1 },
                                                    { 8, 820, 1 },   { 12, 484, 1 }, { 24, 196, 1 } };

    if ((p_width == NULL) || (p_height == NULL)) {
        return -1;
    }

    const _resolution_lut_t *lut = (dss) ? lut_dss : lut_no_dss;

    for (uint8_t i = 0; i < lut_size; i++) {
        if (lut[i]._binning == binning) {
            *p_width = lut[i]._width;
            *p_height = lut[i]._height;
            return 0;
        }
    }
    return -1;
}

int vl53l9_utils_get_csi_resolution(uint8_t binning, vl53l9_dss_mode_t dss, uint16_t *p_width, uint16_t *p_height) {

    const uint8_t lut_size = 6; /* number of entries in the LUT */

    static const _resolution_lut_t lut_dss[] = { { 2, 100, 149 }, { 4, 100, 39 }, { 6, 100, 18 },
                                                 { 8, 100, 9 },   { 12, 100, 6 }, { 24, 100, 3 } };

    static const _resolution_lut_t lut_no_dss[] = { { 2, 100, 138 }, { 4, 100, 36 }, { 6, 100, 17 },
                                                    { 8, 100, 9 },   { 12, 100, 5 }, { 24, 100, 2 } };

    if ((p_width == NULL) || (p_height == NULL)) {
        return -1;
    }

    const _resolution_lut_t *lut = (dss) ? lut_dss : lut_no_dss;

    for (uint8_t i = 0; i < lut_size; i++) {
        if (lut[i]._binning == binning) {
            *p_width = lut[i]._width;
            *p_height = lut[i]._height;
            return 0;
        }
    }
    return -1;
}

int vl53l9_utils_parse_frame(uint8_t *p_buffer, size_t buffer_size, vl53l9_frame_t *p_frame) {

    if ((p_buffer == NULL) || (p_frame == NULL)) {
        return -1;
    }

    p_frame->p_metadata = (vl53l9_meta_t *)&p_buffer[buffer_size - sizeof(vl53l9_meta_t)];

    size_t resolution = p_frame->p_metadata->frame_width * p_frame->p_metadata->frame_height;

    uint16_t frame_size;
    vl53l9_get_raw_buffer_size(p_frame->p_metadata->binning, p_frame->p_metadata->dss_mode, &frame_size);

    if (buffer_size < frame_size) {
        return -1; /* output buffer too small */
    }

    // set pointers to the right location in the raw data buffer
    size_t offset = 0;
    p_frame->p_distance = (vl53l9_distance_t *)&p_buffer[offset];
    offset += (uint16_t)(resolution * 2u);

    p_frame->p_amplitude = (uint16_t *)&p_buffer[offset];
    offset += (uint16_t)(resolution * 2u);

    p_frame->p_ambient = (uint16_t *)&p_buffer[offset];
    offset += (uint16_t)(resolution * 2u);

    if (p_frame->p_metadata->dss_mode) {
        p_frame->p_dss_lut = &p_buffer[offset]; // NOTE: no check since dss is always enabled
    } else {
        p_frame->p_dss_lut = NULL;
    }

    return 0;
}

/* dump frame form csi to avoid overwrite and drop csi padding */
int vl53l9_utils_dump_csi_frame(vl53l9_frame_t *p_frame, uint8_t *p_buffer, size_t buffer_size) {

    if ((p_buffer == NULL) || (p_frame == NULL)) {
        return -1;
    }

    size_t resolution = p_frame->p_metadata->frame_width * p_frame->p_metadata->frame_height;
    size_t dss_size = (p_frame->p_metadata->dss_mode) ? (resolution / 2u) : 0u;

    uint16_t frame_size;
    vl53l9_get_raw_buffer_size(p_frame->p_metadata->binning, p_frame->p_metadata->dss_mode, &frame_size);

    if (buffer_size < frame_size) {
        return -1; /* output buffer too small */
    }

    void *ptr_cursor = p_buffer;

    memcpy(ptr_cursor, p_frame->p_distance, sizeof(uint16_t) * resolution);
    ptr_cursor += resolution * sizeof(uint16_t);
    memcpy(ptr_cursor, p_frame->p_amplitude, sizeof(uint16_t) * resolution);
    ptr_cursor += resolution * sizeof(uint16_t);
    memcpy(ptr_cursor, p_frame->p_ambient, sizeof(uint16_t) * resolution);
    ptr_cursor += resolution * sizeof(uint16_t);

    if (p_frame->p_metadata->dss_mode) {
        memcpy(ptr_cursor, p_frame->p_dss_lut, dss_size);
        ptr_cursor += dss_size;
    }

    memcpy(ptr_cursor, p_frame->p_metadata, sizeof(vl53l9_meta_t));
    ptr_cursor += sizeof(vl53l9_meta_t);

    if ((ptr_cursor - (void *)p_buffer) != frame_size) {
        return -1;
    }

    return 0;
}
