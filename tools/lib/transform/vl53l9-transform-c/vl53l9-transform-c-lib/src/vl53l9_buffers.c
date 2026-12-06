/**
 ******************************************************************************
 * @file    vl53l9_buffers.c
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

#include "vl53l9_buffers.h"
#include "vl53l9_debug_print.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

vl53l9_buffer_t *create_buffers(void) {
    vl53l9_buffer_t *buffers = malloc(sizeof(vl53l9_buffer_t) * (size_t)BUFFER_ID_MAX_ID);

    // temporary buffers, freed after use
    buffers[BUFFER_ID_R2P_1MM_INPUT] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // calibration
    buffers[BUFFER_ID_R2P_COEFF_MAP] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_OFFSET_MAP] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_REF_AMP_NO_EXPO] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_REF_AMP_RAD_NO_EXPO] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_COEFF_NORM_NO_EXPO] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // extract
    buffers[BUFFER_ID_DEPTH_IN] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_AMPLITUDE_IN] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_AMBIENT_IN] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_MSB_IN] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };
    buffers[BUFFER_ID_DSS_LUT_IN] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_UINT8, 0u };
    buffers[BUFFER_ID_EFFECTIVE_SPADS] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // dss
    buffers[BUFFER_ID_DSS_LUT_OUT] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_UINT8, 0u };

    // distance_calibration
    buffers[BUFFER_ID_DEPTH_CALIBRATED] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // tnr
    buffers[BUFFER_ID_TNR_DEPTH] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_TNR_AMPLITUDE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_TNR_AMBIENT] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_TNR_MSB] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };
    buffers[BUFFER_ID_TNR_EFFECTIVE_SPADS] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_TNR_NOISE_REDUCTION] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // ratenorm
    buffers[BUFFER_ID_AMPLITUDE_REF] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_AMPLITUDE_REF_RAD] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_SIGNAL_RATE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_AMBIENT_RATE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_AMBIENT_NORM] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_SIGNAL_AMBIENT_FACTOR] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // reflectance
    buffers[BUFFER_ID_REFLECTANCE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_VALIDITY_LOW_REFL] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };

    // radial_to_perp
    buffers[BUFFER_ID_DEPTH_R2P] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_CENTER_X_R2P] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_DISTORTION_R2P] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_VALIDITY_R2P] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };

    // pointcloud
    buffers[BUFFER_ID_POINTCLOUD] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_POINTCLOUD, 0u };

    // sharpener
    buffers[BUFFER_ID_VALIDITY_SHARPENER] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };
    buffers[BUFFER_ID_SHARPENER_SCORE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };

    // confidence
    buffers[BUFFER_ID_CONFIDENCE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_XTALK_ESTIMATED] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_THRESHOLD_CONFIDENCE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_VALIDITY_CONFIDENCE] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };

    // flying_pixel
    buffers[BUFFER_ID_VALIDITY_FLYING_PIXEL] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_BOOL, 0u };

    // distance_check
    buffers[BUFFER_ID_DEPTH_OUT] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_FLOAT32, 0u };
    buffers[BUFFER_ID_STATUS_OUT] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_UINT8, 0u };

    // depth16
    buffers[BUFFER_ID_DEPTH16_OUT] = (vl53l9_buffer_t){ { NULL }, BUFFER_TYPE_ID_UINT16, 0u };

    return buffers;
}

void destroy_buffers(vl53l9_buffer_t *buffers) {
    if (buffers == NULL) {
        return;
    }

    for (uint32_t i = 0u; i < (uint32_t)BUFFER_ID_MAX_ID; ++i) {
        if (buffers[i].buf.boolean != NULL) {
            free_buffer(&buffers[i]);
        }
    }
    free(buffers);

    buffers = NULL;
}

void free_buffer(vl53l9_buffer_t *buffer) {
    if (buffer->buf.boolean != NULL) {
        free(buffer->buf.boolean);
        buffer->buf.boolean = NULL;
        buffer->size = 0u;
    }
}

bool *get_buffer_bool(vl53l9_buffer_t *buffer, uint32_t size) {
    if (buffer->tid != BUFFER_TYPE_ID_BOOL) {
        return NULL;
    } else if (buffer->buf.boolean == NULL) {
        buffer->buf.boolean = (bool *)malloc(size * sizeof(bool));
        if (buffer->buf.boolean == NULL) {
            DEBUG_PRINT("Allocation failed");
        }
        buffer->size = size;
        return buffer->buf.boolean;
    } else if (buffer->size != size) {
        buffer->buf.boolean = (bool *)realloc(buffer->buf.boolean, size * sizeof(bool));
        if (buffer->buf.f32 == NULL) {
            DEBUG_PRINT("Re-allocation failed");
        }
        buffer->size = size;
        return buffer->buf.boolean;
    }
    return (buffer->tid == BUFFER_TYPE_ID_BOOL) ? buffer->buf.boolean : NULL;
}

float_t *get_buffer_f32(vl53l9_buffer_t *buffer, uint32_t size) {
    if (buffer->tid != BUFFER_TYPE_ID_FLOAT32) {
        return NULL;
    } else if (buffer->buf.f32 == NULL) {
        buffer->buf.f32 = (float_t *)malloc(size * sizeof(float_t));
        if (buffer->buf.f32 == NULL) {
            DEBUG_PRINT("Allocation failed");
        }
        buffer->size = size;
        return buffer->buf.f32;
    } else if (buffer->size != size) {
        buffer->buf.f32 = (float_t *)realloc(buffer->buf.f32, size * sizeof(float_t));
        if (buffer->buf.f32 == NULL) {
            DEBUG_PRINT("Re-allocation failed");
        }
        buffer->size = size;
        return buffer->buf.f32;
    } else {
        return buffer->buf.f32;
    }
}

uint8_t *get_buffer_u8(vl53l9_buffer_t *buffer, uint32_t size) {
    if (buffer->tid != BUFFER_TYPE_ID_UINT8) {
        return NULL;
    } else if (buffer->buf.u8 == NULL) {
        buffer->buf.u8 = (uint8_t *)malloc(size * sizeof(uint8_t));
        if (buffer->buf.u8 == NULL) {
            DEBUG_PRINT("Allocation failed");
        }
        buffer->size = size;
        return buffer->buf.u8;
    } else if (buffer->size != size) {
        buffer->buf.u8 = (uint8_t *)realloc(buffer->buf.u8, size * sizeof(uint8_t));
        if (buffer->buf.f32 == NULL) {
            DEBUG_PRINT("Re-allocation failed");
        }
        buffer->size = size;
        return buffer->buf.u8;
    } else {
        return buffer->buf.u8;
    }
}

uint16_t *get_buffer_u16(vl53l9_buffer_t *buffer, uint32_t size) {
    if (buffer->tid != BUFFER_TYPE_ID_UINT16) {
        return NULL;
    } else if (buffer->buf.u16 == NULL) {
        buffer->buf.u16 = (uint16_t *)malloc(size * sizeof(uint16_t));
        if (buffer->buf.u16 == NULL) {
            DEBUG_PRINT("Allocation failed");
        }
        buffer->size = size;
        return buffer->buf.u16;
    } else if (buffer->size != size) {
        buffer->buf.u16 = (uint16_t *)realloc(buffer->buf.u16, size * sizeof(uint16_t));
        if (buffer->buf.f32 == NULL) {
            DEBUG_PRINT("Re-allocation failed");
        }
        buffer->size = size;
        return buffer->buf.u16;
    } else {
        return buffer->buf.u16;
    }
}

pointcloud_t *get_buffer_pc(vl53l9_buffer_t *buffer, uint32_t size) {
    if (buffer->tid != BUFFER_TYPE_ID_POINTCLOUD) {
        return NULL;
    } else if (buffer->buf.pc == NULL) {
        buffer->buf.pc = (pointcloud_t *)malloc(size * sizeof(pointcloud_t));
        if (buffer->buf.pc == NULL) {
            DEBUG_PRINT("Allocation failed");
        }
        buffer->size = size;
        return buffer->buf.pc;
    } else if (buffer->size != size) {
        buffer->buf.pc = (pointcloud_t *)realloc(buffer->buf.pc, size * sizeof(pointcloud_t));
        if (buffer->buf.f32 == NULL) {
            DEBUG_PRINT("Re-allocation failed");
        }
        buffer->size = size;
        return buffer->buf.pc;
    } else {
        return buffer->buf.pc;
    }
}
