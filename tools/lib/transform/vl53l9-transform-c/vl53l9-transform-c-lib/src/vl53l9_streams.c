/**
 ******************************************************************************
 * @file    vl53l9_streams.c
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

#include "vl53l9_streams.h"
#include "vl53l9_context.h"
#include "vl53l9_debug_print.h"
#include "vl53l9_request.h"
#include "vl53l9_strings.h"

#include "media-c/capabilities.h"
#include "media-c/error.h"
#include "media-c/properties.h"
#include "media-c/property.h"
#include "media-c/stream.h"
#include "media-c/streams.h"
#include "media-c/strings.h"
#include "media-c/value.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define FORMAT_PROPERTY_NAME "format"
#define FORMAT_PROPERTY_TID  VTID_STRING
#define WIDTH_PROPERTY_NAME  "width"
#define WIDTH_PROPERTY_TID   VTID_UINT32
#define HEIGHT_PROPERTY_NAME "height"
#define HEIGHT_PROPERTY_TID  VTID_UINT32

#define CSI_WIDTH  (100u)
#define I3C_HEIGHT (1u)

#define B1_WIDTH_RECT  (108u)
#define B1_HEIGHT_RECT (84u)

#define B1_SIDE_SQUARE (96u)

#define COMPUTE_RESOLUTION(length, binning, crop) (((((length) / (binning)) / 2u) * 2u) - (crop))

#define B2_WIDTH        COMPUTE_RESOLUTION(B1_WIDTH_RECT, 2u, 0u)
#define B2_HEIGHT       COMPUTE_RESOLUTION(B1_HEIGHT_RECT, 2u, 0u)
#define B4_WIDTH        COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 4u, 0u)
#define B4_HEIGHT       COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 4u, 0u)
#define B4_HEIGHT_CROP  COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 4u, 4u)
#define B6_WIDTH        COMPUTE_RESOLUTION(B1_WIDTH_RECT, 6u, 0u)
#define B6_HEIGHT       COMPUTE_RESOLUTION(B1_HEIGHT_RECT, 6u, 0u)
#define B8_WIDTH        COMPUTE_RESOLUTION(B1_WIDTH_RECT, 8u, 0u)
#define B8_HEIGHT       COMPUTE_RESOLUTION(B1_HEIGHT_RECT, 8u, 0u)
#define B12_WIDTH       COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 12u, 0u)
#define B12_HEIGHT      COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 12u, 0u)
#define B12_HEIGHT_CROP COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 12u, 2u)
#define B24_WIDTH       COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 24u, 0u)
#define B24_HEIGHT      COMPUTE_RESOLUTION(B1_SIDE_SQUARE, 24u, 0u)

#define I3C_WIDTH_WITH_DSS(out_width, out_height)    ((((out_width) * (out_height) * 13u) / 2u) + 100u)
#define I3C_WIDTH_WITHOUT_DSS(out_width, out_height) (((out_width) * (out_height) * 6u) + 100u)

#define CSI_HEIGHT_WITH_DSS(out_width, out_height)    ((I3C_WIDTH_WITH_DSS(out_width, out_height) / CSI_WIDTH) + 1u)
#define CSI_HEIGHT_WITHOUT_DSS(out_width, out_height) ((I3C_WIDTH_WITHOUT_DSS(out_width, out_height) / CSI_WIDTH) + 1u)

// exception for binning 1 with DSS : DSS map is in binning 2
#define I3C_WIDTH_WITH_DSS_B1(out_width, out_height)  ((((out_width) * (out_height) * 49u) / 8u) + 100u)
#define CSI_HEIGHT_WITH_DSS_B1(out_width, out_height) ((I3C_WIDTH_WITH_DSS_B1(out_width, out_height) / CSI_WIDTH) + 1u)

#define PROPERTY_LIST(format, width, height)                                                  \
    (property_t[]) {                                                                          \
        { FORMAT_PROPERTY_NAME, { .val.v_string = format, .tid = FORMAT_PROPERTY_TID } },     \
            { WIDTH_PROPERTY_NAME, { .val.v_uint32 = width, .tid = WIDTH_PROPERTY_TID } },    \
            { HEIGHT_PROPERTY_NAME, { .val.v_uint32 = height, .tid = HEIGHT_PROPERTY_TID } }, \
    }

#define STREAM_PROPS(format, width, height)                                                                       \
    (properties_t) {                                                                                              \
        .items = PROPERTY_LIST(format, width, height), .size = 3, .capacity = 3, .item_size = sizeof(property_t), \
    }

/**
 * @brief get output width and height from input width and height
 *
 * @retval MEDIA_ERROR_NONE if input width and height are valid
 * @retval MEDIA_ERROR_INVALID_PARAMETER if input width and height are invalid
 */
static int32_t get_output_size(uint32_t in_width, uint32_t in_height, uint32_t *out_width, uint32_t *out_height);

static properties_t *input_props[] = {
    // input streams with DSS on I3C
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS_B1(B1_WIDTH_RECT, B1_HEIGHT_RECT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS(B2_WIDTH, B2_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS(B4_WIDTH, B4_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS(B6_WIDTH, B6_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS(B8_WIDTH, B8_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS(B12_WIDTH, B12_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, I3C_WIDTH_WITH_DSS(B24_WIDTH, B24_HEIGHT), I3C_HEIGHT),

    // input streams with DSS on CSI
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS_B1(B1_WIDTH_RECT, B1_HEIGHT_RECT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS(B2_WIDTH, B2_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS(B4_WIDTH, B4_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS(B6_WIDTH, B6_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS(B8_WIDTH, B8_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS(B12_WIDTH, B12_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITH_DSS, CSI_WIDTH, CSI_HEIGHT_WITH_DSS(B24_WIDTH, B24_HEIGHT)),

    // input streams without DSS on I3C
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B1_WIDTH_RECT, B1_HEIGHT_RECT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B2_WIDTH, B2_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B4_WIDTH, B4_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B6_WIDTH, B6_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B8_WIDTH, B8_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B12_WIDTH, B12_HEIGHT), I3C_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, I3C_WIDTH_WITHOUT_DSS(B24_WIDTH, B24_HEIGHT), I3C_HEIGHT),

    // input streams without DSS on CSI
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B1_WIDTH_RECT, B1_HEIGHT_RECT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B2_WIDTH, B2_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B4_WIDTH, B4_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B6_WIDTH, B6_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B8_WIDTH, B8_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B12_WIDTH, B12_HEIGHT)),
    &STREAM_PROPS(VL53L9_PXF_RAW_WITHOUT_DSS, CSI_WIDTH, CSI_HEIGHT_WITHOUT_DSS(B24_WIDTH, B24_HEIGHT)),
};

static properties_t *output_depth_props[] = {
    // android poutcloud depth outputs
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_POINTCLOUD, B24_WIDTH, B24_HEIGHT),

    // android depth16 depth outputs
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_DEPTH16, B24_WIDTH, B24_HEIGHT),

    // android depth32 float depth outputs
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_DEPTH, B24_WIDTH, B24_HEIGHT),
};

static properties_t *output_ambient_props[] = {
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_AMBIENT, B24_WIDTH, B24_HEIGHT),
};

static properties_t *output_amplitude_props[] = {
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_AMPLITUDE, B24_WIDTH, B24_HEIGHT),
};

static properties_t *output_confidence_props[] = {
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_CONFIDENCE, B24_WIDTH, B24_HEIGHT),
};

static properties_t *output_reflectance_props[] = {
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_REFLECTANCE, B24_WIDTH, B24_HEIGHT),
};

static properties_t *output_status_props[] = {
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B1_WIDTH_RECT, B1_HEIGHT_RECT),
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B2_WIDTH, B2_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B4_WIDTH, B4_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B6_WIDTH, B6_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B8_WIDTH, B8_HEIGHT),
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B12_WIDTH, B12_HEIGHT_CROP),
    &STREAM_PROPS(VL53L9_PXF_CUSTOM, B24_WIDTH, B24_HEIGHT),
};

static capabilities_t input_caps = { .items = (void *)input_props,
                                     .size = sizeof(input_props) / sizeof(*input_props),
                                     .capacity = sizeof(input_props) / sizeof(*input_props),
                                     .item_size = sizeof(*input_props) };

static capabilities_t output_depth_caps = { .items = (void *)output_depth_props,
                                            .size = sizeof(output_depth_props) / sizeof(*output_depth_props),
                                            .capacity = sizeof(output_depth_props) / sizeof(*output_depth_props),
                                            .item_size = sizeof(*output_depth_props) };

static capabilities_t output_ambient_caps = { .items = (void *)output_ambient_props,
                                              .size = sizeof(output_ambient_props) / sizeof(*output_ambient_props),
                                              .capacity = sizeof(output_ambient_props) / sizeof(*output_ambient_props),
                                              .item_size = sizeof(*output_ambient_props) };

static capabilities_t output_amplitude_caps = { .items = (void *)output_amplitude_props,
                                                .size =
                                                    sizeof(output_amplitude_props) / sizeof(*output_amplitude_props),
                                                .capacity =
                                                    sizeof(output_amplitude_props) / sizeof(*output_amplitude_props),
                                                .item_size = sizeof(*output_amplitude_props) };

static capabilities_t output_confidence_caps = { .items = (void *)output_confidence_props,
                                                 .size =
                                                     sizeof(output_confidence_props) / sizeof(*output_confidence_props),
                                                 .capacity =
                                                     sizeof(output_confidence_props) / sizeof(*output_confidence_props),
                                                 .item_size = sizeof(*output_confidence_props) };

static capabilities_t output_reflectance_caps = {
    .items = (void *)output_reflectance_props,
    .size = sizeof(output_reflectance_props) / sizeof(*output_reflectance_props),
    .capacity = sizeof(output_reflectance_props) / sizeof(*output_reflectance_props),
    .item_size = sizeof(*output_reflectance_props)
};

static capabilities_t output_status_caps = { .items = (void *)output_status_props,
                                             .size = sizeof(output_status_props) / sizeof(*output_status_props),
                                             .capacity = sizeof(output_status_props) / sizeof(*output_status_props),
                                             .item_size = sizeof(*output_status_props) };

static streams_t streams = {
    .items = (void *)(const stream_t[]){ { .name = STREAM_RAW_NAME,
                                           .description = STREAM_RAW_DESCRIPTION,
                                           .direction = DIRECTION_INPUT,
                                           .capabilities = (capabilities_t *)&input_caps },
                                         { .name = STREAM_DEPTH_NAME,
                                           .description = STREAM_DEPTH_DESCRIPTION,
                                           .direction = DIRECTION_OUTPUT,
                                           .capabilities = (capabilities_t *)&output_depth_caps },
                                         { .name = STREAM_AMBIENT_NAME,
                                           .description = STREAM_AMBIENT_DESCRIPTION,
                                           .direction = DIRECTION_OUTPUT,
                                           .capabilities = (capabilities_t *)&output_ambient_caps },
                                         { .name = STREAM_AMPLITUDE_NAME,
                                           .description = STREAM_AMPLITUDE_DESCRIPTION,
                                           .direction = DIRECTION_OUTPUT,
                                           .capabilities = (capabilities_t *)&output_amplitude_caps },
                                         { .name = STREAM_CONFIDENCE_NAME,
                                           .description = STREAM_CONFIDENCE_DESCRIPTION,
                                           .direction = DIRECTION_OUTPUT,
                                           .capabilities = (capabilities_t *)&output_confidence_caps },
                                         { .name = STREAM_REFLECTANCE_NAME,
                                           .description = STREAM_REFLECTANCE_DESCRIPTION,
                                           .direction = DIRECTION_OUTPUT,
                                           .capabilities = (capabilities_t *)&output_reflectance_caps },
                                         { .name = STREAM_STATUS_NAME,
                                           .description = STREAM_STATUS_DESCRIPTION,
                                           .direction = DIRECTION_OUTPUT,
                                           .capabilities = (capabilities_t *)&output_status_caps } },
    .size = 7,
    .capacity = 7,
    .item_size = sizeof(stream_t)
};

const streams_t *get_streams(void) {
    return &streams;
}

const strings_t *get_stream_dependencies(const char *name) {
#if (VL53L9_TRANSFORM_LIGHT == 1)
    (void)name;
    return NULL;
#else
    const stream_t *found_stream = streams_find(&streams, name);

    if (found_stream == NULL) {
        DEBUG_PRINT("Stream \"%s\" not found", name);
        return NULL;
    }

    static const char *output_streams_names[] = { STREAM_DEPTH_NAME,      STREAM_AMPLITUDE_NAME,   STREAM_AMBIENT_NAME,
                                                  STREAM_CONFIDENCE_NAME, STREAM_REFLECTANCE_NAME, STREAM_STATUS_NAME };

    static const char *input_streams_names[] = { STREAM_RAW_NAME };

    static const strings_t input_dependencies = { .items = (void *)output_streams_names,
                                                  .size = sizeof(output_streams_names) / sizeof(*output_streams_names),
                                                  .capacity =
                                                      sizeof(output_streams_names) / sizeof(*output_streams_names),
                                                  .item_size = sizeof(*output_streams_names) };

    static const strings_t outputs_dependencies = { .items = (void *)input_streams_names,
                                                    .size = sizeof(input_streams_names) / sizeof(*input_streams_names),
                                                    .capacity =
                                                        sizeof(input_streams_names) / sizeof(*input_streams_names),
                                                    .item_size = sizeof(*input_streams_names) };

    if ((bool)strcmp(name, STREAM_RAW_NAME)) {
        return &outputs_dependencies;
    } else {
        return &input_dependencies;
    }
#endif
}

// TODO : implement input queries
capabilities_t *get_compatible_caps(const char *name, const char *dependent_stream_name,
                                    const capabilities_t *dependent_stream_caps) {
#if (VL53L9_TRANSFORM_LIGHT == 1)
    (void)name;
    (void)dependent_stream_name;
    (void)dependent_stream_caps;
    return NULL;
#else
    if ((bool)strcmp(dependent_stream_name, STREAM_RAW_NAME)) {
        DEBUG_PRINT("Only querying output caps from \"%s\" is implemented", STREAM_RAW_NAME);
        return NULL;
    }

    if (dependent_stream_caps->size != (size_t)1u) {
        DEBUG_PRINT("You can only query capabilities from a single capability");
        return NULL;
    }

    const stream_t *queried_stream = streams_find(&streams, name);
    if (queried_stream == NULL) {
        DEBUG_PRINT("Stream \"%s\" not found", name);
        return NULL;
    }

    // requesting input capabilities from output ones
    if (!(bool)strcmp(name, STREAM_RAW_NAME)) {
        DEBUG_PRINT("Querying input capabilities from output capabilities is unimplemented");
        return NULL;
    }

    const stream_t *dep_stream = streams_find(&streams, name);
    if (dep_stream == NULL) {
        DEBUG_PRINT("Stream \"%s\" not found", name);
        return NULL;
    }

    if (!(bool)strcmp(name, dependent_stream_name)) {
        DEBUG_PRINT("Can't query capabilities when input and output stream are identical");
        return NULL;
    }

    // at this point we have to make sure the input capabilities are valid input capabilities
    const properties_t *dep_props = *capabilities_get(dependent_stream_caps, 0);
    const property_t *format_prop = properties_find(dep_props, FORMAT_PROPERTY_NAME);
    const property_t *width_prop = properties_find(dep_props, WIDTH_PROPERTY_NAME);
    const property_t *height_prop = properties_find(dep_props, HEIGHT_PROPERTY_NAME);
    if ((format_prop == NULL) || (width_prop == NULL) || (height_prop == NULL)) {
        DEBUG_PRINT("Querying capabilities needs dependency capabilities to have format, height and width properties");
        return NULL;
    }
    if (format_prop->value.tid != FORMAT_PROPERTY_TID) {
        DEBUG_PRINT("Format property type is incorrect");
        return NULL;
    }
    if (width_prop->value.tid != WIDTH_PROPERTY_TID) {
        DEBUG_PRINT("Width property type is incorrect");
        return NULL;
    }
    if (height_prop->value.tid != HEIGHT_PROPERTY_TID) {
        DEBUG_PRINT("Height property type is incorrect");
        return NULL;
    }
    if ((bool)strcmp(format_prop->value.val.v_string, VL53L9_PXF_RAW_WITH_DSS) &&
        (bool)strcmp(format_prop->value.val.v_string, VL53L9_PXF_RAW_WITHOUT_DSS)) {
        DEBUG_PRINT("Input stream must be either \"%s\" or \"%s\"", VL53L9_PXF_RAW_WITH_DSS,
                    VL53L9_PXF_RAW_WITHOUT_DSS);
        return NULL;
    }

    uint32_t out_width = 0;
    uint32_t out_height = 0;
    const int32_t error =
        get_output_size(width_prop->value.val.v_uint32, height_prop->value.val.v_uint32, &out_width, &out_height);
    if (error != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("invalid input resolution : %ux%u", width_prop->value.val.v_uint32,
                    height_prop->value.val.v_uint32);
        return NULL;
    }

    capabilities_t *ret_caps = capabilities_new(1);
    for (size_t i = 0; i < queried_stream->capabilities->size; ++i) {
        properties_t *props_candidate = *capabilities_get(queried_stream->capabilities, i);
        uint32_t width_candidate = properties_find(props_candidate, WIDTH_PROPERTY_NAME)->value.val.v_uint32;
        uint32_t height_candidate = properties_find(props_candidate, HEIGHT_PROPERTY_NAME)->value.val.v_uint32;
        if ((width_candidate == out_width) && (height_candidate == out_height)) {
            capabilities_add(ret_caps, &props_candidate);
        }
    }

    return ret_caps;
#endif
}

int32_t set_stream_capabilities(const char *stream_name, const capabilities_t *caps, request_t *request) {
    if ((stream_name == NULL) || (caps == NULL) || (request == NULL)) {
        DEBUG_PRINT("Function need all arguments to be populated");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    const stream_t *found_stream = streams_find(get_streams(), stream_name);
    if (found_stream == NULL) {
        DEBUG_PRINT("Stream name \"%s\" does not exists", stream_name);
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    if (caps->size != 1u) {
        DEBUG_PRINT("Only one capability can be set at a time");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    const properties_t *req_props = *capabilities_get(caps, 0);
    const property_t *req_format_prop = properties_find(req_props, FORMAT_PROPERTY_NAME);
    const property_t *req_width_prop = properties_find(req_props, WIDTH_PROPERTY_NAME);
    const property_t *req_height_prop = properties_find(req_props, HEIGHT_PROPERTY_NAME);
    if ((req_format_prop == NULL) || (req_width_prop == NULL) || (req_height_prop == NULL)) {
        DEBUG_PRINT("To set capabilities, you need to send format, height and width properties");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }
    if (req_format_prop->value.tid != FORMAT_PROPERTY_TID) {
        DEBUG_PRINT("Format property type is incorrect");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }
    if (req_width_prop->value.tid != WIDTH_PROPERTY_TID) {
        DEBUG_PRINT("Width property type is incorrect");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }
    if (req_height_prop->value.tid != HEIGHT_PROPERTY_TID) {
        DEBUG_PRINT("Height property type is incorrect");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }
    const char *req_format = req_format_prop->value.val.v_string;
    const uint32_t *req_width = &req_width_prop->value.val.v_uint32;
    const uint32_t *req_height = &req_height_prop->value.val.v_uint32;

    const capabilities_t *ref_caps = found_stream->capabilities;

    // check if requesterd caps are valid
    const char *format = NULL;
    const uint32_t *width = NULL;
    const uint32_t *height = NULL;
    bool are_requested_caps_valid = false;
    for (uint32_t i = 0u; i < ref_caps->size; ++i) {
        const properties_t *it_props = *capabilities_get(ref_caps, i);
        format = properties_find(it_props, FORMAT_PROPERTY_NAME)->value.val.v_string;
        width = &properties_find(it_props, WIDTH_PROPERTY_NAME)->value.val.v_uint32;
        height = &properties_find(it_props, HEIGHT_PROPERTY_NAME)->value.val.v_uint32;
        if (!(bool)strcmp(req_format, format) && (*req_width == *width) && (*req_height == *height)) {
            are_requested_caps_valid = true;
            break;
        }
    }
    if (!are_requested_caps_valid) {
        DEBUG_PRINT("Capabilities tuple \"%s\" \"%u\" \"%u\" is invalid", req_format, *req_width, *req_height);
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    DEBUG_PRINT("Configuring capability tuple \"%s\" - \"%u\"- \"%u\" for stream \"%s\"", format, *width, *height,
                stream_name);

    // manage input request
    if (!(bool)strcmp(stream_name, STREAM_RAW_NAME)) {
        if (request->is_input_requested) {
            if (!is_format_requested(request, format) || (*width != request->input_width) ||
                (*height != request->input_height)) {
                DEBUG_PRINT("Configuring different input from the already configured one, discarding all previous "
                            "configurations");
                reset_request(request);
            }
        }
        edit_request(format, width, height, request);
    } else {
        if (request->is_output_requested) {
            uint32_t out_width, out_height;
            get_output_size(request->input_width, request->input_height, &out_width, &out_height);
            if ((out_width != request->output_width) || (out_height != request->output_height)) {
                DEBUG_PRINT("Output capabilities to set are incompatible with already configured input");
                return MEDIA_ERROR_INVALID_CONFIGURATION;
            }
            if ((*width != request->output_width) || (*height != request->output_height)) {
                DEBUG_PRINT("Output capabilities to set are incompatible with already configured output(s)");
                return MEDIA_ERROR_INVALID_CONFIGURATION;
            }
        } else if (request->is_input_requested) {
            uint32_t out_width, out_height;
            get_output_size(request->input_width, request->input_height, &out_width, &out_height);
            if ((out_width != *req_width) || (out_height != *req_height)) {
                DEBUG_PRINT("Output capabilities to set are incompatible with already configured input");
                return MEDIA_ERROR_INVALID_CONFIGURATION;
            }
        }
        edit_request(format, width, height, request);
    }

    return MEDIA_ERROR_NONE;
}

// private functions definition
int32_t get_output_size(uint32_t in_width, uint32_t in_height, uint32_t *out_width, uint32_t *out_height) {
    int32_t error = MEDIA_ERROR_NONE;

    if (in_width == 100u) {
        switch (in_height) {
        case CSI_HEIGHT_WITH_DSS_B1(B1_WIDTH_RECT, B1_HEIGHT_RECT):
        case CSI_HEIGHT_WITHOUT_DSS(B1_WIDTH_RECT, B1_HEIGHT_RECT):
            *out_width = B1_WIDTH_RECT;
            *out_height = B1_HEIGHT_RECT;
            break;

        case CSI_HEIGHT_WITH_DSS(B2_WIDTH, B2_HEIGHT):
        case CSI_HEIGHT_WITHOUT_DSS(B2_WIDTH, B2_HEIGHT):
            *out_width = B2_WIDTH;
            *out_height = B2_HEIGHT;
            break;

        case CSI_HEIGHT_WITH_DSS(B4_WIDTH, B4_HEIGHT):
        case CSI_HEIGHT_WITHOUT_DSS(B4_WIDTH, B4_HEIGHT):
            *out_width = B4_WIDTH;
            *out_height = B4_HEIGHT_CROP;
            break;

        case CSI_HEIGHT_WITH_DSS(B6_WIDTH, B6_HEIGHT):
        case CSI_HEIGHT_WITHOUT_DSS(B6_WIDTH, B6_HEIGHT):
            *out_width = B6_WIDTH;
            *out_height = B6_HEIGHT;
            break;

        case CSI_HEIGHT_WITH_DSS(B8_WIDTH, B8_HEIGHT): // CSI height is the same with or without DSS
            *out_width = B8_WIDTH;
            *out_height = B8_HEIGHT;
            break;

        case CSI_HEIGHT_WITH_DSS(B12_WIDTH, B12_HEIGHT):
        case CSI_HEIGHT_WITHOUT_DSS(B12_WIDTH, B12_HEIGHT):
            *out_width = B12_WIDTH;
            *out_height = B12_HEIGHT_CROP;
            break;

        case CSI_HEIGHT_WITH_DSS(B24_WIDTH, B24_HEIGHT):
        case CSI_HEIGHT_WITHOUT_DSS(B24_WIDTH, B24_HEIGHT):
            *out_width = B24_WIDTH;
            *out_height = B24_HEIGHT;
            break;

        default:
            error = MEDIA_ERROR_INVALID_PARAMETER;
            break;
        }
    } else if (in_height == 1u) {
        switch (in_width) {
        case I3C_WIDTH_WITH_DSS_B1(B1_WIDTH_RECT, B1_HEIGHT_RECT):
        case I3C_WIDTH_WITHOUT_DSS(B1_WIDTH_RECT, B1_HEIGHT_RECT):
            *out_width = B1_WIDTH_RECT;
            *out_height = B1_HEIGHT_RECT;
            break;

        case I3C_WIDTH_WITH_DSS(B2_WIDTH, B2_HEIGHT):
        case I3C_WIDTH_WITHOUT_DSS(B2_WIDTH, B2_HEIGHT):
            *out_width = B2_WIDTH;
            *out_height = B2_HEIGHT;
            break;

        case I3C_WIDTH_WITH_DSS(B4_WIDTH, B4_HEIGHT):
        case I3C_WIDTH_WITHOUT_DSS(B4_WIDTH, B4_HEIGHT):
            *out_width = B4_WIDTH;
            *out_height = B4_HEIGHT_CROP;
            break;

        case I3C_WIDTH_WITH_DSS(B6_WIDTH, B6_HEIGHT):
        case I3C_WIDTH_WITHOUT_DSS(B6_WIDTH, B6_HEIGHT):
            *out_width = B6_WIDTH;
            *out_height = B6_HEIGHT;
            break;

        case I3C_WIDTH_WITH_DSS(B8_WIDTH, B8_HEIGHT):
        case I3C_WIDTH_WITHOUT_DSS(B8_WIDTH, B8_HEIGHT):
            *out_width = B8_WIDTH;
            *out_height = B8_HEIGHT;
            break;

        case I3C_WIDTH_WITH_DSS(B12_WIDTH, B12_HEIGHT):
        case I3C_WIDTH_WITHOUT_DSS(B12_WIDTH, B12_HEIGHT):
            *out_width = B12_WIDTH;
            *out_height = B12_HEIGHT_CROP;
            break;

        case I3C_WIDTH_WITH_DSS(B24_WIDTH, B24_HEIGHT):
        case I3C_WIDTH_WITHOUT_DSS(B24_WIDTH, B24_HEIGHT):
            *out_width = B24_WIDTH;
            *out_height = B24_HEIGHT;
            break;

        default:
            error = MEDIA_ERROR_INVALID_PARAMETER;
            break;
        }
    } else {
        error = MEDIA_ERROR_INVALID_PARAMETER;
    }

    return error;
}
