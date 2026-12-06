/**
 ******************************************************************************
 * @file    vl53l9_macros.h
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

// NOTE: in case of memory allocation failure, application should call finalize() to free already allocated resources
// and avoid memory leaks
// TODO: use more explicit error codes to differentiate between different failure cases (e.g. memory allocation failure,
// invalid input, etc.)
#define CHECK_ALLOC(ptr)                                                          \
    do {                                                                          \
        if ((ptr) == NULL) {                                                      \
            DEBUG_PRINT("Memory allocation failed at %s:%d", __FILE__, __LINE__); \
            return MEDIA_ERROR_UNKNOWN;                                           \
        }                                                                         \
    } while (0)

#define MAX_DISTANCE_RANGE     (8500u)
#define MAX_DISTANCE_PRECISION (8800u)
