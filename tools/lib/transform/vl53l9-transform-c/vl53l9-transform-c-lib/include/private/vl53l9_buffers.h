/**
 ******************************************************************************
 * @file    vl53l9_buffers.h
 * @author  IMD Software Team
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2026 STMicroelectronics.
 * All rights reserved.
 *
 * This software is licensed under terms that can be found in the LICENSE file
 * in the root directory of this software component.
 * If no LICENSE file comes with this BUFFER_ID_software, it is provided AS-IS.
 *
 ******************************************************************************
 */

#pragma once

#include <media-c/buffer.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Android pointcloud conntainer, easy to cast pointcloud_t* to a regular float array
 */
typedef struct {
    float_t x;
    float_t y;
    float_t z;
    float_t c;
} pointcloud_t;

/**
 * @brief buffer pointer union to avoid using and casting void*
 */
typedef union {
    bool *boolean;
    float_t *f32;
    uint8_t *u8;
    uint16_t *u16;
    pointcloud_t *pc;
} buffer_type_u;

/**
 * @brief buffer type enum to associate with buffer_type_u to enfore static types of buffers
 */
typedef enum {
    BUFFER_TYPE_ID_BOOL,
    BUFFER_TYPE_ID_FLOAT32,
    BUFFER_TYPE_ID_UINT8,
    BUFFER_TYPE_ID_UINT16,
    BUFFER_TYPE_ID_POINTCLOUD
} buffer_type_id_e;

/**
 * @brief singular buffer struct
 *
 * @param buf the actual buffer
 * @param tid associated type ID to enforce a static type of the buffer
 * @param size associated size of the buffer, allows for realloc if the buffer is requested for a different size
 */
typedef struct {
    buffer_type_u buf;
    buffer_type_id_e tid;
    uint32_t size;
} vl53l9_buffer_t;

/**
 * @brief buffer enum list
 *
 */
typedef enum {
    // temporary buffers, freed after use
    BUFFER_ID_R2P_1MM_INPUT,

    // calibration
    BUFFER_ID_R2P_COEFF_MAP,
    BUFFER_ID_OFFSET_MAP,
    BUFFER_ID_REF_AMP_NO_EXPO,
    BUFFER_ID_REF_AMP_RAD_NO_EXPO,
    BUFFER_ID_COEFF_NORM_NO_EXPO,

    // extract
    BUFFER_ID_DEPTH_IN,
    BUFFER_ID_AMPLITUDE_IN,
    BUFFER_ID_AMBIENT_IN,
    BUFFER_ID_MSB_IN,
    BUFFER_ID_DSS_LUT_IN,
    BUFFER_ID_EFFECTIVE_SPADS,

    // dss
    BUFFER_ID_DSS_LUT_OUT,

    // distance_calibration
    BUFFER_ID_DEPTH_CALIBRATED,

    // tnr
    BUFFER_ID_TNR_DEPTH,
    BUFFER_ID_TNR_AMPLITUDE,
    BUFFER_ID_TNR_AMBIENT,
    BUFFER_ID_TNR_MSB,
    BUFFER_ID_TNR_EFFECTIVE_SPADS,
    BUFFER_ID_TNR_NOISE_REDUCTION,

    // ratenorm
    BUFFER_ID_AMPLITUDE_REF,
    BUFFER_ID_AMPLITUDE_REF_RAD,
    BUFFER_ID_SIGNAL_RATE,
    BUFFER_ID_AMBIENT_RATE,
    BUFFER_ID_AMBIENT_NORM,
    BUFFER_ID_SIGNAL_AMBIENT_FACTOR,

    // reflectance
    BUFFER_ID_REFLECTANCE,
    BUFFER_ID_VALIDITY_LOW_REFL,

    // radial_to_perp
    BUFFER_ID_DEPTH_R2P,
    BUFFER_ID_CENTER_X_R2P,
    BUFFER_ID_DISTORTION_R2P,
    BUFFER_ID_VALIDITY_R2P,

    // pointcloud
    BUFFER_ID_POINTCLOUD,

    // sharpener
    BUFFER_ID_VALIDITY_SHARPENER,
    BUFFER_ID_SHARPENER_SCORE,

    // confidence
    BUFFER_ID_CONFIDENCE,
    BUFFER_ID_XTALK_ESTIMATED,
    BUFFER_ID_THRESHOLD_CONFIDENCE,
    BUFFER_ID_VALIDITY_CONFIDENCE,

    // flying_pixel
    BUFFER_ID_VALIDITY_FLYING_PIXEL,

    // distance_check
    BUFFER_ID_DEPTH_OUT,
    BUFFER_ID_STATUS_OUT,

    // depth16
    BUFFER_ID_DEPTH16_OUT,

    BUFFER_ID_MAX_ID
} buffer_id_e;

/**
 * @brief create the default buffer list on heap
 *
 * @details all buffers are available to access through get_buffer functions
 *
 * @return vl53l9_buffer_t*
 */
vl53l9_buffer_t *create_buffers(void);

/**
 * @brief destroy buffers if allocated and the list
 *
 * @param buffers allocated buffer list
 */
void destroy_buffers(vl53l9_buffer_t *buffers);

/**
 * @brief free buffer given in argument, can accept an uninitialized buffer
 *
 * @param buffer
 */
void free_buffer(vl53l9_buffer_t *buffer);

/**
 * @brief return an allocated buffer if the buffer in question is supposed to be a bool buffer
 *
 * @details allocate the buffer if not, reallocate the buffer if size is different from the buffer's current size
 *
 * @param buffer buffer to get the pointer out of
 * @param size size of the allocation you want
 *
 * @return NULL if allocation failed or if the buffer is not a bool buffer
 */
bool *get_buffer_bool(vl53l9_buffer_t *buffer, uint32_t size);

/**
 * @brief return an allocated buffer if the buffer in question is supposed to be a float buffer
 *
 * @details allocate the buffer if not, reallocate the buffer if size is different from the buffer's current size
 *
 * @param buffer buffer to get the pointer out of
 * @param size size of the allocation you want
 *
 * @return NULL if allocation failed or if the buffer is not a float buffer
 */
float_t *get_buffer_f32(vl53l9_buffer_t *buffer, uint32_t size);

/**
 * @brief return an allocated buffer if the buffer in question is supposed to be a uint8 buffer
 *
 * @details allocate the buffer if not, reallocate the buffer if size is different from the buffer's current size
 *
 * @param buffer buffer to get the pointer out of
 * @param size size of the allocation you want
 *
 * @return NULL if allocation failed or if the buffer is not a uint8 buffer
 */
uint8_t *get_buffer_u8(vl53l9_buffer_t *buffer, uint32_t size);

/**
 * @brief return an allocated buffer if the buffer in question is supposed to be a uint16 buffer
 *
 * @details allocate the buffer if not, reallocate the buffer if size is different from the buffer's current size
 *
 * @param buffer buffer to get the pointer out of
 * @param size size of the allocation you want
 *
 * @return NULL if allocation failed or if the buffer is not a uint16 buffer
 */
uint16_t *get_buffer_u16(vl53l9_buffer_t *buffer, uint32_t size);

/**
 * @brief return an allocated buffer if the buffer in question is supposed to be a pointcloud buffer
 *
 * @details allocate the buffer if not, reallocate the buffer if size is different from the buffer's current size
 *
 * @param buffer buffer to get the pointer out of
 * @param size size of the allocation you want
 *
 * @return NULL if allocation failed or if the buffer is not a pointcloud buffer
 */
pointcloud_t *get_buffer_pc(vl53l9_buffer_t *buffer, uint32_t size);
