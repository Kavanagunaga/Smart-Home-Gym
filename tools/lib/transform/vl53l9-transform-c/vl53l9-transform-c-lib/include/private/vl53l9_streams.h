/**
 ******************************************************************************
 * @file    vl53l9_streams.h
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

#include "vl53l9_context.h"

#include "media-c/streams.h"
#include "media-c/strings.h"

#include <stdint.h>

#define VL53L9_PXF_RAW_WITH_DSS    "3DMD"
#define VL53L9_PXF_RAW_WITHOUT_DSS "3DMX"
#define VL53L9_PXF_POINTCLOUD      "ZAPC"
#define VL53L9_PXF_DEPTH16         "ZA16"
#define VL53L9_PXF_DEPTH           "ZF32"
#define VL53L9_PXF_AMBIENT         "IF32"
#define VL53L9_PXF_AMPLITUDE       "AF32"
#define VL53L9_PXF_CONFIDENCE      "CF32"
#define VL53L9_PXF_REFLECTANCE     "RF32"
#define VL53L9_PXF_CUSTOM          "CU32"

/**
 * @brief return a pointer to the statically allocated streams container
 *
 * @return const streams_t*
 */
const streams_t *get_streams(void);

/**
 * @brief return the dependencies of the stream whose name is given in argument
 *
 * @param name name of the stream to find dependencies of
 * @return const strings_t* statically allocated strings container listing dependencies, NULL if name is not a valid
 * stream name
 */
const strings_t *get_stream_dependencies(const char *name);

/**
 * @brief return compatible capabilities of the stream name given it's dependencies
 *
 * @param name name of the stream to find capabilities of
 * @param dependent_stream_name stream name of the dependency
 * @param dependent_stream_caps stream capabilities of the dependency
 * @return capabilities_t* dynamically allocated capabilities container filled with compatible capabilities, NULL if one
 * of the arguments are NULL or invalid
 */
capabilities_t *get_compatible_caps(const char *name, const char *dependent_stream_name,
                                    const capabilities_t *dependent_stream_caps);

/**
 * @brief check the stream name and caps against what's available and against a request
 *
 * @param stream_name stream name to request
 * @param caps capabilities of the stream name to request
 * @param request request to act on
 *
 * @retval MEDIA_ERROR_NONE request updated
 * @retval MEDIA_ERROR_INVALID_PARAMETER parameters are either not populated or invalid
 * @retval MEDIA_ERROR_INVALID_CONFIGURATION parameters are valid but requested caps and stream name are incompatible
 * with the request given in argument
 */
int32_t set_stream_capabilities(const char *stream_name, const capabilities_t *caps, request_t *request);
