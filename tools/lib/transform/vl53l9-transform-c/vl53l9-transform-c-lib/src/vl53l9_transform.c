/**
 ******************************************************************************
 * @file    vl53l9_transform.c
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

#include "vl53l9_transform.h"
#include "about.h"
#include "media-c/buffer.h"
#include "media-c/controls.h"
#include "media-c/error.h"
#include "media-c/memory.h"
#include "media-c/properties.h"
#include "media-c/property.h"
#include "media-c/stream_buffer.h"
#include "media-c/stream_buffers.h"
#include "media-c/strings.h"
#include "media-c/value.h"
#include "vl53l9_buffers.h"
#include "vl53l9_calib.h"
#include "vl53l9_context.h"
#include "vl53l9_controls.h"
#include "vl53l9_debug_print.h"
#include "vl53l9_macros.h"
#include "vl53l9_metadata.h"
#include "vl53l9_streams.h"
#include "vl53l9_strings.h"

#include "confidence.h"
#include "depth16.h"
#include "distance_calibration.h"
#include "distance_check.h"
#include "dss.h"
#include "extract.h"
#include "flying_pixel.h"
#include "radial_to_perp.h"
#include "ratenorm.h"
#include "reflectance.h"
#include "sharpener.h"
#include "tnr.h"

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SIX_STEP_SCALER (2.9f)

#define NB_SHOTS_STEP_1   (0)
#define NB_SHOTS_STEP_4_5 (1)
#define NB_SHOTS_STEP_6   (2)
#define NB_SHOTS_STEP_7   (3)

/* private types */

typedef struct {
    transform_t transform;
    _context_t ctx;
} _vl53l9_transform_t;

// private functions prototypes

// transform api implementation

static int _get_streams(_vl53l9_transform_t *const self, const streams_t **streams);
static int _get_controls(_vl53l9_transform_t *const self, const controls_t **controls);
static int _about(_vl53l9_transform_t *self, const properties_t **properties);
static int _query_stream_capabilities(_vl53l9_transform_t *self, const char *name, capabilities_t **caps);
static media_error_t _get_last_error(_vl53l9_transform_t *self);

static int _do_initialize(_vl53l9_transform_t *const self);
static int _do_release(_vl53l9_transform_t *const self);
static int _do_prepare(_vl53l9_transform_t *const self);
static int _do_finalize(_vl53l9_transform_t *const self);
static int _do_get_control(_vl53l9_transform_t *const self, const char *const name, value_t *value);
static int _do_set_control(_vl53l9_transform_t *const self, const char *name, const value_t value);
static int _do_get_stream_capabilities(_vl53l9_transform_t *const self, const char *const stream_name,
                                           const capabilities_t **caps);
static int _do_set_stream_capabilities(_vl53l9_transform_t *const self, const char *const stream_name,
                                           const capabilities_t *caps);
static int _do_query_memory_allocation(_vl53l9_transform_t *const self, const char *const name,
                                           properties_t **constraints);

static int _query_stream_dependencies(_vl53l9_transform_t *const self, const char *name,
                                          const strings_t **dependencies);
static int _query_compatible_stream_caps(_vl53l9_transform_t *const self, const char *name,
                                             const char *dependent_stream_name,
                                             const capabilities_t *dependent_stream_caps,
                                             capabilities_t **compatible_caps);
static int _do_process_stream(_vl53l9_transform_t *const self, const stream_buffers_t *stream_buffers);

// helpers
static void _build_nb_shots(vl53l9_metadata_t *const, uint32_t nb_shots[4]);

// post-processing blocks wrappers
static int32_t _process_extract(_context_t *, vl53l9_metadata_t *, memory_t *);
static int32_t _process_dss(_context_t *, vl53l9_metadata_t *);
static int32_t _process_confidence(_context_t *, vl53l9_metadata_t *);
static int32_t _process_distance_calibration(_context_t *, vl53l9_metadata_t *);
static int32_t _process_tnr(_context_t *, vl53l9_metadata_t *);
static int32_t _process_ratenorm(_context_t *, vl53l9_metadata_t *);
static int32_t _process_reflectance(_context_t *, vl53l9_metadata_t *);
static int32_t _process_radial_to_perp(_context_t *, vl53l9_metadata_t *);
static int32_t _process_sharpener(_context_t *, vl53l9_metadata_t *);
static int32_t _process_flying_pixel(_context_t *, vl53l9_metadata_t *);
static int32_t _process_distance_check(_context_t *, vl53l9_metadata_t *);
static int32_t _process_pointcloud(_context_t *, vl53l9_metadata_t *);
static int32_t _process_depth16(_context_t *, vl53l9_metadata_t *);

media_t *media_create(void) {
    return (media_t *)vl53l9_transform_create();
}

void media_destroy(media_t *self) {
    vl53l9_transform_destroy((transform_t *)self);
}

transform_t *vl53l9_transform_create(void) {
    _vl53l9_transform_t *vl53l9_transform = (_vl53l9_transform_t *)malloc(sizeof(_vl53l9_transform_t));
    if (vl53l9_transform == NULL) {
        DEBUG_PRINT("Failed to allocate memory for transform instance");
        return NULL;
    }

    *vl53l9_transform = (_vl53l9_transform_t) {
        .transform = {
            .media = {
                /* public*/
                .get_version = (void (*)(const media_t*, uint32_t*, uint32_t*, uint32_t*))transform_get_version,
                .get_streams = (int (*)(const media_t*, const streams_t**))_get_streams,
                .get_controls = (int (*)(const struct _media *, const controls_t**))_get_controls,
                .about = (int (*)(const struct _media *, const properties_t**))_about,
                .query_stream_capabilities = (int (*)(const struct _media *, const char *, capabilities_t **))_query_stream_capabilities,
                .get_last_error = (media_error_t (*)(const struct _media *))_get_last_error,

                /* private */
                .do_initialize = (int (*)(const media_t*))_do_initialize,
                .do_release = (int (*)(const media_t*))_do_release,
                .do_prepare = (int (*)(const media_t*))_do_prepare,
                .do_finalize = (int (*)(const media_t*))_do_finalize,
                .do_get_control = (int (*)(const media_t*, const char*, value_t*))_do_get_control,
                .do_set_control = (int (*)(const media_t*, const char*, const value_t))_do_set_control,
                .do_get_stream_capabilities = (int (*)(const struct _media *, const char *const, const capabilities_t**))_do_get_stream_capabilities,
                .do_set_stream_capabilities = (int (*)(const struct _media *, const char *const, const capabilities_t*))_do_set_stream_capabilities,
                .do_query_memory_allocation = (int (*)(const struct _media *, const char *const, properties_t **))_do_query_memory_allocation,
            },
            .query_stream_dependencies = (int (*)(const transform_t*, const char *, const strings_t**))_query_stream_dependencies,
            .query_compatible_stream_caps = (int (*)(const transform_t*, const char *, const char *, const capabilities_t *, capabilities_t **))_query_compatible_stream_caps,
            .do_process_stream = (int (*)(const transform_t*, const stream_buffers_t *))_do_process_stream,
        }
    };

    return (transform_t *)vl53l9_transform;
}

void vl53l9_transform_destroy(transform_t *self) {
    _vl53l9_transform_t *vl53l9_transform = (_vl53l9_transform_t *)self;

    // free transform instance
    free(vl53l9_transform);
}

static int _do_initialize(_vl53l9_transform_t *self) {
    DEBUG_PRINT("Enter");
    self->ctx = init_context();
    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _do_release(_vl53l9_transform_t *self) {
    DEBUG_PRINT("Enter");
    reset_context(&self->ctx);
    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _do_prepare(_vl53l9_transform_t *self) {
    DEBUG_PRINT("Enter");

    _context_t *ctx = &self->ctx;

    // make sure that mandatory controls have been set, otherwise return error
    uint8_t *calib_buffer = (uint8_t *)*ctx->controls.calib_buffer;

    // apply default values if control is not set
    if (calib_buffer == NULL) {
        vl53l9_calib_default_apply(&ctx->calib);
        DEBUG_PRINT("Using default calibration data");
    } else {
        // extract calibration data from buffers if all controls are set
        vl53l9_calib_parse_data(calib_buffer, &ctx->calib);
    }

    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _do_finalize(_vl53l9_transform_t *self) {
    DEBUG_PRINT("Enter");
    reset_context(&self->ctx);
    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _do_get_control(_vl53l9_transform_t *self, const char *const name, value_t *const value) {
    DEBUG_PRINT("Enter");
    int32_t error = vl53l9_get_control(self->ctx.controls_container, name, value);
    DEBUG_PRINT("Exit");
    return error;
}

static int _do_set_control(_vl53l9_transform_t *self, const char *name, const value_t value) {
    DEBUG_PRINT("Enter");
    int32_t error = vl53l9_set_control(self->ctx.controls_container, name, value);
    DEBUG_PRINT("Exit");
    return error;
}

// TODO: set capabilities to const to avoid modification (to avoid copying them as well)
static int _do_get_stream_capabilities(_vl53l9_transform_t *self, const char *const stream_name,
                                           const capabilities_t **caps) {

    DEBUG_PRINT("Enter");
    (void)self; // unused parameter

    if ((stream_name == NULL) || (caps == NULL)) {
        DEBUG_PRINT("NULL pointers given in argument");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    const stream_t *stream = streams_find(get_streams(), stream_name);

    if (stream == NULL) {
        DEBUG_PRINT("Invalid stream name");
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    *caps = stream->capabilities;

    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _do_set_stream_capabilities(_vl53l9_transform_t *self, const char *const stream_name,
                                           const capabilities_t *caps) {
    DEBUG_PRINT("Enter");
    const int32_t error = set_stream_capabilities(stream_name, caps, &self->ctx.request);
    DEBUG_PRINT("Exit");
    return error;
}

static int _get_streams(_vl53l9_transform_t *self, const streams_t **streams) {
    DEBUG_PRINT("Enter");
    (void)self;
    *streams = get_streams();
    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _get_controls(_vl53l9_transform_t *self, const controls_t **controls) {
    DEBUG_PRINT("Enter");
    (void)self;
    *controls = vl53l9_get_static_default_controls();
    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

static int _about(_vl53l9_transform_t *self, const properties_t **properties) {
    DEBUG_PRINT("Enter");
    (void)self;

    static const property_t about_props_array[] = {
        { "name", { .val.v_string = VL53L9_TRANSFORM_C_NAME, VTID_STRING } },
        { "description", { .val.v_string = VL53L9_TRANSFORM_C_DESCRIPTION, VTID_STRING } },
        { "version", { .val.v_string = VL53L9_TRANSFORM_C_VERSION, VTID_STRING } }
    };

    static const properties_t about_props = { .items = (void *)about_props_array,
                                              .size = sizeof(about_props_array) / sizeof(*about_props_array),
                                              .capacity = sizeof(about_props_array) / sizeof(*about_props_array),
                                              .item_size = sizeof(*about_props_array) };

    *properties = &about_props;

    DEBUG_PRINT("Exit");
    return -0;
}

// TODO: once implemented, add compilation check on VL53L9_TRANSFORM_LIGHT
static int _query_stream_capabilities(_vl53l9_transform_t *self, const char *name, capabilities_t **caps) {
    (void)self;
    (void)name;
    (void)caps;
    return MEDIA_ERROR_UNIMPLEMENTED; // TODO: implement this function
}

static int _query_stream_dependencies(_vl53l9_transform_t *const self, const char *name,
                                          const strings_t **dependencies) {
    (void)self;

    if ((dependencies == NULL) || (name == NULL)) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    const strings_t *deps = get_stream_dependencies(name);

    if (deps == NULL) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    } else {
        *dependencies = deps;
    }
    return MEDIA_ERROR_NONE;
}

static int _do_process_stream(_vl53l9_transform_t *self, const stream_buffers_t *stream_buffers) {

    DEBUG_PRINT("Enter");
    int32_t ret = MEDIA_ERROR_NONE;

    // retrieve private context associated with the current instance
    _context_t *ctx = &self->ctx;

    // retrieve input and output buffers
    const stream_buffer_t *input_stream_buffer = stream_buffers_find(stream_buffers, STREAM_RAW_NAME);
    const stream_buffer_t *distance_stream_buffer = stream_buffers_find(stream_buffers, STREAM_DEPTH_NAME);
    const stream_buffer_t *amplitude_stream_buffer = stream_buffers_find(stream_buffers, STREAM_AMPLITUDE_NAME);
    const stream_buffer_t *ambient_stream_buffer = stream_buffers_find(stream_buffers, STREAM_AMBIENT_NAME);
    const stream_buffer_t *confidence_stream_buffer = stream_buffers_find(stream_buffers, STREAM_CONFIDENCE_NAME);
    const stream_buffer_t *reflectance_stream_buffer = stream_buffers_find(stream_buffers, STREAM_REFLECTANCE_NAME);
    const stream_buffer_t *status_stream_buffer = stream_buffers_find(stream_buffers, STREAM_STATUS_NAME);

    // TODO: these flags should be stored in the context and used to determine which outputs need to be computed
    // TODO: also check buffer size against request
    // TODO: also check stream pixel format against request
    bool is_distance_output_requested = distance_stream_buffer != NULL;
    bool is_amplitude_output_requested = amplitude_stream_buffer != NULL;
    bool is_ambient_output_requested = ambient_stream_buffer != NULL;
    bool is_confidence_output_requested = confidence_stream_buffer != NULL;
    bool is_reflectance_output_requested = reflectance_stream_buffer != NULL;
    bool is_status_output_requested = status_stream_buffer != NULL;

    // TODO: return error if no output stream is requested

    // make sure capabilities have been previously set for each requested output stream
    if (input_stream_buffer == NULL) {
        DEBUG_PRINT("Raw stream not provided");
        return MEDIA_ERROR_INVALID_STATE;
    }
    if (is_distance_output_requested != ctx->request.is_any_depth_requested) {
        DEBUG_PRINT("Depth request and capabilities set prior do not match");
        return MEDIA_ERROR_INVALID_STATE;
    }
    if (is_amplitude_output_requested != ctx->request.is_amplitude_requested) {
        DEBUG_PRINT("Amplitude request and capabilities set prior do not match");
        return MEDIA_ERROR_INVALID_STATE;
    }
    if (is_ambient_output_requested != ctx->request.is_ambient_requested) {
        DEBUG_PRINT("Ambient request and capabilities set prior do not match");
        return MEDIA_ERROR_INVALID_STATE;
    }
    if (is_confidence_output_requested != ctx->request.is_confidence_requested) {
        DEBUG_PRINT("Confidence request and capabilities set prior do not match");
        return MEDIA_ERROR_INVALID_STATE;
    }
    if (is_reflectance_output_requested != ctx->request.is_reflectance_requested) {
        DEBUG_PRINT("Reflectance request and capabilities set prior do not match");
        return MEDIA_ERROR_INVALID_STATE;
    }
    if (is_status_output_requested != ctx->request.is_status_requested) {
        DEBUG_PRINT("Status request and capabilities set prior do not match");
        return MEDIA_ERROR_INVALID_STATE;
    }

    // TODO: make sure that the input buffer size is consistent with the provided capabilities

    // parse status line to extract metadata
    vl53l9_metadata_t meta;
    // TODO: check list size and returned pointer validity
    memory_t *input_memory = memories_get(input_stream_buffer->buffer.memories, 0);
    vl53l9_extract_metadata(input_memory->data, input_memory->size, &meta);

    uint32_t width = (meta.crop_enable != 0u) ? meta.crop_x_size : meta.frame_width;
    uint32_t height = (meta.crop_enable != 0u) ? meta.crop_y_size : meta.frame_height;
    uint32_t resolution = width * height;

    // NOTE: calibration maps are allocated and computed during the first frame processing
    if (ctx->is_first_frame) {
        ret = compute_calibration_maps(&ctx->calib, ctx->buffers, meta.binning, width, height);
        if (ret != MEDIA_ERROR_NONE) {
            DEBUG_PRINT("Failed to compute calibration maps");
            return ret;
        }

        if (*ctx->controls.bypass_tnr_algo == false) {
            // NOTE: only dynamic alloction is supported for the moment
            // reset flag is already set when creating the algo context
            ctx->tnr = vl53l9_algo_tnr_create_dynamic_context(resolution, malloc, free);
            // TODO: add error handling
        }

        if (*ctx->controls.bypass_sharpener_filter == false) {
            ctx->sharpener =
                vl53l9_algo_sharpener_create_dynamic_context(resolution, SHARPENER_MODE_OPTIM, malloc, free);
            // TODO: add error handling
        }

        if (ctx->request.is_pointcloud_requested && *ctx->controls.bypass_r2p_algo) {
            DEBUG_PRINT("Pointcloud output requested but r2p algo is bypassed, forcing algo execution");
            *ctx->controls.bypass_r2p_algo = false;
        }

        ctx->is_first_frame = false;
    }

    ret = _process_extract(ctx, &meta, input_memory);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to extract data from input buffer");
        return ret;
    }

    ret = _process_dss(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to process dss data");
        return ret;
    }

    ret = _process_distance_calibration(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply distance calibration");
        return ret;
    }

    ret = _process_tnr(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply temporal noise reduction");
        return ret;
    }

    ret = _process_confidence(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to compute confidence");
        return ret;
    }

    ret = _process_ratenorm(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply rate normalization");
        return ret;
    }

    ret = _process_reflectance(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to compute reflectance");
        return ret;
    }

    ret = _process_radial_to_perp(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply radial to perpendicular correction");
        return ret;
    }

    ret = _process_sharpener(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply sharpener filter");
        return ret;
    }

    ret = _process_flying_pixel(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply flying pixel filter");
        return ret;
    }

    ret = _process_distance_check(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to apply distance check");
        return ret;
    }

    ret = _process_pointcloud(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to compute pointcloud");
        return ret;
    }

    ret = _process_depth16(ctx, &meta);
    if (ret != MEDIA_ERROR_NONE) {
        DEBUG_PRINT("Failed to compute depth16");
        return ret;
    }

    // fill output data if data is requested

    memory_t *output_memory = NULL;

    // TODO: check list size and returned pointer validity
    // TODO: make sure memories are big enough to hold the data
    if (is_distance_output_requested) {
        output_memory = memories_get(distance_stream_buffer->buffer.memories, 0);
        if (ctx->request.is_pointcloud_requested) {
            pointcloud_t *pointcloud = get_buffer_pc(&ctx->buffers[BUFFER_ID_POINTCLOUD], resolution);
            CHECK_ALLOC(pointcloud);
            (void)memcpy((void *)output_memory->data, (void *)pointcloud, resolution * sizeof(*pointcloud));
        } else if (ctx->request.is_depth16_requested) {
            uint16_t *depth16_out = get_buffer_u16(&ctx->buffers[BUFFER_ID_DEPTH16_OUT], resolution);
            CHECK_ALLOC(depth16_out);
            (void)memcpy((void *)output_memory->data, (void *)depth16_out, resolution * sizeof(*depth16_out));
        } else {
            float_t *depth_out = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_OUT], resolution);
            CHECK_ALLOC(depth_out);
            (void)memcpy((void *)output_memory->data, (void *)depth_out, resolution * sizeof(*depth_out));
        }
    }
    if (is_amplitude_output_requested) {
        output_memory = memories_get(amplitude_stream_buffer->buffer.memories, 0);
        float_t *signal_rate = get_buffer_f32(&ctx->buffers[BUFFER_ID_SIGNAL_RATE], resolution);
        CHECK_ALLOC(signal_rate);
        (void)memcpy((void *)output_memory->data, (void *)signal_rate, resolution * sizeof(*signal_rate));
    }
    if (is_ambient_output_requested) {
        output_memory = memories_get(ambient_stream_buffer->buffer.memories, 0);
        float_t *ambient_rate = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMBIENT_RATE], resolution);
        CHECK_ALLOC(ambient_rate);
        (void)memcpy((void *)output_memory->data, (void *)ambient_rate, resolution * sizeof(*ambient_rate));
    }
    if (is_confidence_output_requested) {
        output_memory = memories_get(confidence_stream_buffer->buffer.memories, 0);
        float_t *confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_CONFIDENCE], resolution);
        CHECK_ALLOC(confidence);
        (void)memcpy((void *)output_memory->data, (void *)confidence, resolution * sizeof(*confidence));
    }
    if (is_reflectance_output_requested) {
        output_memory = memories_get(reflectance_stream_buffer->buffer.memories, 0);
        float_t *reflectance = get_buffer_f32(&ctx->buffers[BUFFER_ID_REFLECTANCE], resolution);
        CHECK_ALLOC(reflectance);
        (void)memcpy((void *)output_memory->data, (void *)reflectance, resolution * sizeof(*reflectance));
    }
    if (is_status_output_requested) {
        output_memory = memories_get(status_stream_buffer->buffer.memories, 0);
        // NOTE: need to copy data element by element to convert from uint8_t to uint32_t
        uint8_t *src = get_buffer_u8(&ctx->buffers[BUFFER_ID_STATUS_OUT], resolution);
        CHECK_ALLOC(src);
        float_t *dst = (float_t *)output_memory->data;

        for (size_t i = 0; i < resolution; i++) {
            dst[i] = (float_t)(src[i]);
        }
    }

    DEBUG_PRINT("Exit");
    return MEDIA_ERROR_NONE;
}

// NOTE: this function allocates memory that should be freed by the caller
static int _query_compatible_stream_caps(_vl53l9_transform_t *const self, const char *name,
                                             const char *dependent_stream_name,
                                             const capabilities_t *dependent_stream_caps,
                                             capabilities_t **compatible_caps) {
    if ((self == NULL) || (name == NULL) || (dependent_stream_name == NULL) || (dependent_stream_caps == NULL) ||
        (compatible_caps == NULL)) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    if (dependent_stream_caps->size != 1u) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    *compatible_caps = get_compatible_caps(name, dependent_stream_name, dependent_stream_caps);

    if (*compatible_caps == NULL) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    } else {
        return MEDIA_ERROR_NONE;
    }
}

static int _do_query_memory_allocation(_vl53l9_transform_t *const self, const char *const name,
                                           properties_t **constraints) {
    // Basic implementation - for VL53L9, we can provide default memory allocation constraints
    // This is a simplified implementation that can be extended based on actual requirements

    if ((self == NULL) || (name == NULL) || (constraints == NULL)) {
        return MEDIA_ERROR_INVALID_PARAMETER;
    }

    // For now, return empty constraints (to be expanded based on actual memory requirements)
    *constraints = NULL;

    return MEDIA_ERROR_UNIMPLEMENTED;
}

static media_error_t _get_last_error(_vl53l9_transform_t *self) {
    DEBUG_PRINT("Enter");
    (void)self;
    DEBUG_PRINT("Function not implemented");
    DEBUG_PRINT("Exit");
    return (media_error_t){ .code = MEDIA_ERROR_NONE, .message = NULL };
}

/* private functions */

static void _build_nb_shots(vl53l9_metadata_t *const meta, uint32_t nb_shots[4]) {

    nb_shots[0] = ((uint32_t)meta->nb_shot_step1_lsb) | ((uint32_t)meta->nb_shot_step1_mid << 8) |
                  ((uint32_t)meta->nb_shot_step1_msb << 16);
    nb_shots[1] = ((uint32_t)meta->nb_shot_step4_5_lsb) | ((uint32_t)meta->nb_shot_step4_5_mid << 8) |
                  ((uint32_t)meta->nb_shot_step4_5_msb << 16);
    nb_shots[2] = ((uint32_t)meta->nb_shot_step6_lsb) | ((uint32_t)meta->nb_shot_step6_mid << 8) |
                  ((uint32_t)meta->nb_shot_step6_msb << 16);
    nb_shots[3] = ((uint32_t)meta->nb_shot_step7_lsb) | ((uint32_t)meta->nb_shot_step7_mid << 8) |
                  ((uint32_t)meta->nb_shot_step7_msb << 16);
}

/* postprocessing components wrappers */

// predecessors: none
static int32_t _process_extract(_context_t *ctx, vl53l9_metadata_t *meta, memory_t *input) {

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // prepare inputs
    const uint8_t *raw_in = (const uint8_t *)input->data;
    const float_t *dss_coeffs_in =
        (meta->nb_step == 6u) ? ctx->calib.dss_long_effective_spad : ctx->calib.dss_short_effective_spad;
    const bool is_dss_enabled = (meta->dss_mode != (uint16_t)0u);
    uint8_t *dss_in_buffer = NULL;
    if (is_dss_enabled) {
        dss_in_buffer = get_buffer_u8(&ctx->buffers[BUFFER_ID_DSS_LUT_IN], resolution);
        CHECK_ALLOC(dss_in_buffer);
    }

    // prepare outputs
    float_t *depth_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_IN], resolution);
    float_t *amplitude_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMPLITUDE_IN], resolution);
    float_t *ambient_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMBIENT_IN], resolution);
    bool *msb_in = get_buffer_bool(&ctx->buffers[BUFFER_ID_MSB_IN], resolution);
    CHECK_ALLOC(depth_in);
    CHECK_ALLOC(amplitude_in);
    CHECK_ALLOC(ambient_in);
    CHECK_ALLOC(msb_in);

    return vl53l9_algo_extract(/* input */
                               raw_in, dss_coeffs_in,

                               /* output */
                               depth_in, amplitude_in, ambient_in, msb_in, dss_in_buffer,

                               /* parameters */
                               meta->frame_width, meta->frame_height, (bool)meta->crop_enable, meta->crop_x_offset,
                               meta->crop_y_offset, meta->crop_x_size, meta->crop_y_size, is_dss_enabled);
}

// predecessors: extract
static int32_t _process_dss(_context_t *ctx, vl53l9_metadata_t *meta) {
    // prepare parameters
    dss_params_t params = { 0 };
    vl53l9_algo_dss_init_default_params(&params);
    const float_t *dss_coeffs_in =
        (meta->nb_step == 6u) ? ctx->calib.dss_long_effective_spad : ctx->calib.dss_short_effective_spad;
    memcpy(params.dss_lut, dss_coeffs_in, sizeof(ctx->calib.dss_long_effective_spad));
    params.optical_offset_x = ctx->calib.optical_offset_x;
    params.optical_offset_y = ctx->calib.optical_offset_y;
    params.dss_mode = meta->dss_mode;
    params.binning = (uint32_t)meta->binning;
    const uint32_t width = (meta->crop_enable != 0u) ? (uint32_t)meta->crop_x_size : (uint32_t)meta->frame_width;
    const uint32_t height = (meta->crop_enable != 0u) ? (uint32_t)meta->crop_y_size : (uint32_t)meta->frame_height;
    const uint32_t resolution = width * height;
    const uint8_t default_lut_key = (uint8_t)meta->default_dss_lut;
    const bool is_dss_enabled = (meta->dss_mode != (uint16_t)0u);

    // prepare inputs
    const uint8_t *dss_in = NULL;
    if (is_dss_enabled) {
        dss_in = get_buffer_u8(&ctx->buffers[BUFFER_ID_DSS_LUT_IN], resolution);
        CHECK_ALLOC(dss_in);
    }

    // prepare outputs
    uint8_t *dss_lut_out = get_buffer_u8(&ctx->buffers[BUFFER_ID_DSS_LUT_OUT], resolution);
    float_t *effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_EFFECTIVE_SPADS], resolution);
    CHECK_ALLOC(dss_lut_out);
    CHECK_ALLOC(effective_spads);

    return vl53l9_algo_dss(/* input */
                           dss_in,

                           /* output */
                           dss_lut_out, effective_spads, &ctx->max_spads,

                           /* parameters */
                           &params, width, height, default_lut_key);
}

// predecessors: dss
static int32_t _process_confidence(_context_t *ctx, vl53l9_metadata_t *meta) {

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // compute exposures from metadata
    uint32_t nb_shots[4]; // steps 1, 4-5, 6, 7
    _build_nb_shots(meta, nb_shots);

    // prepare parameters
    confidence_params_t params = { 0 };
    vl53l9_algo_confidence_init_default_params(&params);
    params.cover_glass = *ctx->controls.cover_glass;
    params.threshold_scaler = *ctx->controls.conf_threshold_scaler;
    params.threshold_scaler_cover_glass = *ctx->controls.conf_threshold_scaler_cover_glass;
    params.xtalk_coeff = 0.9f;

    const bool tnr_bypassed =
        (*ctx->controls.bypass_tnr_algo != false) ||
        ((meta->binning == (uint16_t)1u) && ((meta->default_dss_lut < 6u) || (meta->dss_mode > (uint16_t)0u)));

    // prepare inputs
    float_t *tnr_ambient = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMBIENT], resolution);
    float_t *tnr_amplitude = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMPLITUDE], resolution);
    bool *tnr_msb = get_buffer_bool(&ctx->buffers[BUFFER_ID_TNR_MSB], resolution);
    float_t *tnr_effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_EFFECTIVE_SPADS], resolution);
    CHECK_ALLOC(tnr_ambient);
    CHECK_ALLOC(tnr_amplitude);
    CHECK_ALLOC(tnr_msb);
    CHECK_ALLOC(tnr_effective_spads);
    float_t *tnr_noise_reduction = NULL;
    if (!tnr_bypassed) {
        tnr_noise_reduction = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_NOISE_REDUCTION], resolution);
        CHECK_ALLOC(tnr_noise_reduction);
    }

    // prepare outputs
    float_t *confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_CONFIDENCE], resolution);
    float_t *threshold_confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_THRESHOLD_CONFIDENCE], resolution);
    bool *validity_confidence = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_CONFIDENCE], resolution);
    float_t *xtalk_estimated = get_buffer_f32(&ctx->buffers[BUFFER_ID_XTALK_ESTIMATED], resolution);
    CHECK_ALLOC(confidence);
    CHECK_ALLOC(threshold_confidence);
    CHECK_ALLOC(validity_confidence);
    CHECK_ALLOC(xtalk_estimated);

    return vl53l9_algo_confidence(/* input */
                                  tnr_ambient, tnr_amplitude, tnr_msb, tnr_effective_spads, tnr_noise_reduction,

                                  /* output */
                                  confidence, threshold_confidence, validity_confidence, xtalk_estimated,

                                  /* parameters */
                                  &params, resolution, meta->nb_step, meta->ambient_attenuation, nb_shots);
}

// predecessors: dss
static int32_t _process_distance_calibration(_context_t *ctx, vl53l9_metadata_t *meta) {

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // prepare params
    distance_calibration_params_t params = { 0 };
    vl53l9_algo_distance_calibration_init_default_params(&params);
    params.nlc_mode = (meta->binning == (uint16_t)1u) ? 0u : 1u;
    // NOTE: when using experimental nlc_mode, then ratenorm must be executed before distance calibration

    // prepare inputs
    float_t *depth_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_IN], resolution);
    float_t *offset_map = get_buffer_f32(&ctx->buffers[BUFFER_ID_OFFSET_MAP], resolution);
    uint8_t *dss_lut_out = get_buffer_u8(&ctx->buffers[BUFFER_ID_DSS_LUT_OUT], resolution);
    CHECK_ALLOC(depth_in);
    CHECK_ALLOC(offset_map);
    CHECK_ALLOC(dss_lut_out);

    // prepare outputs
    float_t *depth_calibrated = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_CALIBRATED], resolution);
    CHECK_ALLOC(depth_calibrated);

    return vl53l9_algo_distance_calibration(/* input */
                                            depth_in, offset_map, dss_lut_out,

                                            /* output */
                                            depth_calibrated,

                                            /* parameters */
                                            &params, resolution, meta->nb_step);
}

// predecessors: distance calibration
static int32_t _process_tnr(_context_t *ctx, vl53l9_metadata_t *meta) {

    uint32_t width = (meta->crop_enable != 0u) ? meta->crop_x_size : meta->frame_width;
    uint32_t height = (meta->crop_enable != 0u) ? meta->crop_y_size : meta->frame_height;
    uint32_t resolution = width * height;

    const bool conditional_bypass =
        (meta->binning == (uint16_t)1u) && ((meta->default_dss_lut < 6u) || (meta->dss_mode > (uint16_t)0u));

    // if bypass enable point filtered outputs to raw inputs
    if (*ctx->controls.bypass_tnr_algo || conditional_bypass) {
        // allocate memory for output buffers and then copy previous algo data
        float_t *tnr_depth = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_DEPTH], resolution);
        float_t *depth_calibrated = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_CALIBRATED], resolution);
        float_t *tnr_amplitude = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMPLITUDE], resolution);
        float_t *amplitude_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMPLITUDE_IN], resolution);
        float_t *tnr_ambient = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMBIENT], resolution);
        float_t *ambient_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMBIENT_IN], resolution);
        bool *tnr_msb = get_buffer_bool(&ctx->buffers[BUFFER_ID_TNR_MSB], resolution);
        bool *msb_in = get_buffer_bool(&ctx->buffers[BUFFER_ID_MSB_IN], resolution);
        float_t *tnr_effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_EFFECTIVE_SPADS], resolution);
        float_t *effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_EFFECTIVE_SPADS], resolution);

        CHECK_ALLOC(tnr_depth);
        CHECK_ALLOC(depth_calibrated);
        CHECK_ALLOC(tnr_amplitude);
        CHECK_ALLOC(amplitude_in);
        CHECK_ALLOC(tnr_ambient);
        CHECK_ALLOC(ambient_in);
        CHECK_ALLOC(tnr_msb);
        CHECK_ALLOC(msb_in);
        CHECK_ALLOC(tnr_effective_spads);
        CHECK_ALLOC(effective_spads);

        (void)memcpy(tnr_depth, depth_calibrated, resolution * sizeof(float_t));
        (void)memcpy(tnr_amplitude, amplitude_in, resolution * sizeof(float_t));
        (void)memcpy(tnr_ambient, ambient_in, resolution * sizeof(float_t));
        (void)memcpy(tnr_msb, msb_in, resolution * sizeof(bool));
        (void)memcpy(tnr_effective_spads, effective_spads, resolution * sizeof(float_t));

        return 0;
    }

    // prepare parameters
    tnr_params_t params = { 0 };
    vl53l9_algo_tnr_init_default_params(&params);
    params.tnr.max_counter = *ctx->controls.tnr_max_counter;
    if (*ctx->controls.tnr_reset_memory) {
        vl53l9_algo_tnr_reset(&ctx->tnr);
        *ctx->controls.tnr_reset_memory = false;
    }
    params.ref_amplitude_ch1_long = meta->ref_amplitude_ch1_long;
    params.ref_amplitude_ch2_long = meta->ref_amplitude_ch2_long;
    params.ref_amplitude_ch1_short = meta->ref_amplitude_ch1_short;
    params.ref_amplitude_ch2_short = meta->ref_amplitude_ch2_short;
    params.system.pulse_width = (meta->nb_step == 6u) ? 2.6f : 1.3f;
    params.system.window_last_step = (meta->nb_step == 6u) ? 8.0f : 4.0f;

    // compute exposures from metadata
    uint32_t nb_shots[4];
    _build_nb_shots(meta, nb_shots);
    uint32_t current_expo_0 = nb_shots[0];
    uint32_t current_expo_1 = nb_shots[1];
    uint32_t current_expo_2 = nb_shots[2];
    uint32_t current_expo_3 = nb_shots[3];

    // prepare inputs
    float_t *depth_calibrated = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_CALIBRATED], resolution);
    float_t *amplitude_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMPLITUDE_IN], resolution);
    float_t *ambient_in = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMBIENT_IN], resolution);
    bool *msb_in = get_buffer_bool(&ctx->buffers[BUFFER_ID_MSB_IN], resolution);
    float_t *effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_EFFECTIVE_SPADS], resolution);
    CHECK_ALLOC(depth_calibrated);
    CHECK_ALLOC(amplitude_in);
    CHECK_ALLOC(ambient_in);
    CHECK_ALLOC(msb_in);
    CHECK_ALLOC(effective_spads);

    // prepare outputs
    float_t *tnr_depth = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_DEPTH], resolution);
    float_t *tnr_amplitude = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMPLITUDE], resolution);
    float_t *tnr_ambient = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMBIENT], resolution);
    bool *tnr_msb = get_buffer_bool(&ctx->buffers[BUFFER_ID_TNR_MSB], resolution);
    float_t *tnr_effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_EFFECTIVE_SPADS], resolution);
    float_t *tnr_noise_reduction = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_NOISE_REDUCTION], resolution);
    CHECK_ALLOC(tnr_depth);
    CHECK_ALLOC(tnr_amplitude);
    CHECK_ALLOC(tnr_ambient);
    CHECK_ALLOC(tnr_msb);
    CHECK_ALLOC(tnr_effective_spads);
    CHECK_ALLOC(tnr_noise_reduction);

    return vl53l9_algo_tnr(/* inputs */
                           depth_calibrated, amplitude_in, ambient_in, msb_in, effective_spads,
                           /* outputs */
                           tnr_depth, tnr_amplitude, tnr_ambient, tnr_msb, tnr_effective_spads, tnr_noise_reduction,
                           /* params */
                           &params, &ctx->tnr, width, height, current_expo_0, current_expo_1, current_expo_2,
                           current_expo_3, meta->ambient_attenuation, meta->nb_step);
}

// predecessors: dss
static int32_t _process_ratenorm(_context_t *ctx, vl53l9_metadata_t *meta) {

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // prepare parameters
    ratenorm_params_t params = { 0 };
    vl53l9_algo_ratenorm_init_default_params(&params);
    params.fast_mode = true;
    params.ref_scaler = ctx->calib.amplitude_scaler;
    params.ref_distance = ctx->calib.amplitude_distance;
    params.ref_reflectance = ctx->calib.amplitude_reflectance;
    params.ref_expo = ctx->calib.amplitude_exposure;
    params.max_spads = ctx->max_spads;

    // compute exposures from metadata
    uint32_t nb_shots[4]; // steps 1, 4-5, 6, 7
    _build_nb_shots(meta, nb_shots);
    uint32_t expo_sf = nb_shots[1];
    uint32_t expo_sc = nb_shots[2];
    uint32_t expo_sa = nb_shots[3];

    // prepapre inputs
    float_t *tnr_amplitude = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMPLITUDE], resolution);
    float_t *tnr_ambient = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMBIENT], resolution);
    float_t *tnr_effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_EFFECTIVE_SPADS], resolution);
    bool *tnr_msb = get_buffer_bool(&ctx->buffers[BUFFER_ID_TNR_MSB], resolution);
    float_t *ref_amp_no_expo = get_buffer_f32(&ctx->buffers[BUFFER_ID_REF_AMP_NO_EXPO], resolution);
    float_t *ref_amp_rad_no_expo = get_buffer_f32(&ctx->buffers[BUFFER_ID_REF_AMP_RAD_NO_EXPO], resolution);
    float_t *coeff_norm_no_expo = get_buffer_f32(&ctx->buffers[BUFFER_ID_COEFF_NORM_NO_EXPO], resolution);
    CHECK_ALLOC(tnr_amplitude);
    CHECK_ALLOC(tnr_ambient);
    CHECK_ALLOC(tnr_effective_spads);
    CHECK_ALLOC(tnr_msb);
    CHECK_ALLOC(ref_amp_no_expo);
    CHECK_ALLOC(ref_amp_rad_no_expo);
    CHECK_ALLOC(coeff_norm_no_expo);

    // prepare outputs
    float_t *amplitude_ref = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMPLITUDE_REF], resolution);
    float_t *amplitude_ref_rad = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMPLITUDE_REF_RAD], resolution);
    float_t *signal_rate = get_buffer_f32(&ctx->buffers[BUFFER_ID_SIGNAL_RATE], resolution);
    float_t *ambient_rate = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMBIENT_RATE], resolution);
    float_t *ambient_norm = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMBIENT_NORM], resolution);
    float_t *signal_ambient_factor = get_buffer_f32(&ctx->buffers[BUFFER_ID_SIGNAL_AMBIENT_FACTOR], resolution);
    CHECK_ALLOC(amplitude_ref);
    CHECK_ALLOC(amplitude_ref_rad);
    CHECK_ALLOC(signal_rate);
    CHECK_ALLOC(ambient_rate);
    CHECK_ALLOC(ambient_norm);
    CHECK_ALLOC(signal_ambient_factor);

    return vl53l9_algo_ratenorm_compute_rates(/* input */
                                              tnr_amplitude, tnr_ambient, tnr_effective_spads, tnr_msb, ref_amp_no_expo,
                                              ref_amp_rad_no_expo, coeff_norm_no_expo,

                                              /* output */
                                              amplitude_ref, amplitude_ref_rad, signal_rate, ambient_rate, ambient_norm,
                                              signal_ambient_factor,

                                              /* parameters */
                                              &params, resolution, meta->nb_step, expo_sf, expo_sc, expo_sa,
                                              meta->ambient_attenuation);
}

// predecessors: tnr, rate norm
static int32_t _process_reflectance(_context_t *ctx, vl53l9_metadata_t *meta) {

    /**
     * TODO: manage bypass, one solution would be output dummy data when bypass is enabled,
     * otherwise force bypass to false if output is requested by user or any other algo on the pipeline path
     */

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // prepare parameters
    reflectance_params_t params = { 0 };
    vl53l9_algo_reflectance_init_default_params(&params);
    params.max_spads = ctx->max_spads;
    params.min_refl_thr = *ctx->controls.minimum_reflectance;
    params.max_refl_thr = 200.0f;
    params.correction_factor = 1.05f; // NOTE: coefficient specific to this implementation
    params.sq_law_exponent = 2.0f;    // NOTE: coefficient specific to this implementation
    params.cover_glass = *ctx->controls.cover_glass;

    // compute exposures from metadata
    uint32_t nb_shots[4]; // steps 1, 4-5, 6, 7
    _build_nb_shots(meta, nb_shots);
    uint32_t expo_sf = nb_shots[1];
    uint32_t expo_sc = nb_shots[2];

    // prepare inputs
    float_t *tnr_depth = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_DEPTH], resolution);
    float_t *tnr_amplitude = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_AMPLITUDE], resolution);
    bool *tnr_msb = get_buffer_bool(&ctx->buffers[BUFFER_ID_TNR_MSB], resolution);
    float_t *tnr_effective_spads = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_EFFECTIVE_SPADS], resolution);
    float_t *amplitude_ref_rad = get_buffer_f32(&ctx->buffers[BUFFER_ID_AMPLITUDE_REF_RAD], resolution);
    float_t *signal_ambient_factor = get_buffer_f32(&ctx->buffers[BUFFER_ID_SIGNAL_AMBIENT_FACTOR], resolution);
    CHECK_ALLOC(tnr_depth);
    CHECK_ALLOC(tnr_amplitude);
    CHECK_ALLOC(tnr_msb);
    CHECK_ALLOC(tnr_effective_spads);
    CHECK_ALLOC(amplitude_ref_rad);
    CHECK_ALLOC(signal_ambient_factor);

    // prepare outputs
    float_t *reflectance = get_buffer_f32(&ctx->buffers[BUFFER_ID_REFLECTANCE], resolution);
    bool *validity_low_refl = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_LOW_REFL], resolution);
    bool *high_refl_validity = NULL; // required only for validation purposes
    CHECK_ALLOC(reflectance);
    CHECK_ALLOC(validity_low_refl);

    return vl53l9_algo_reflectance(/* input */
                                   tnr_depth, tnr_amplitude, tnr_msb, tnr_effective_spads, amplitude_ref_rad,
                                   signal_ambient_factor,

                                   /* output */
                                   reflectance, validity_low_refl, high_refl_validity,

                                   /* parameters */
                                   &params, resolution, expo_sf, expo_sc, meta->nb_step);
}

// predecessors: tnr
static int32_t _process_radial_to_perp(_context_t *ctx, vl53l9_metadata_t *meta) {

    uint32_t width = (meta->crop_enable != 0u) ? meta->crop_x_size : meta->frame_width;
    uint32_t height = (meta->crop_enable != 0u) ? meta->crop_y_size : meta->frame_height;
    uint32_t resolution = width * height;

    // handle bypass
    if (*ctx->controls.bypass_r2p_algo) {
        // allocate memory for output buffers and then copy previous algo data
        float_t *tnr_depth = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_DEPTH], resolution);
        CHECK_ALLOC(tnr_depth);

        float_t *depth_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_R2P], resolution);
        CHECK_ALLOC(depth_r2p);

        (void)memcpy(depth_r2p, tnr_depth, resolution * sizeof(float_t));
        return 0;
    }

    // prepare parameters
    radial_to_perp_params_t params = { 0 };
    vl53l9_algo_radial_to_perp_init_default_params(&params);
    params.residual_offset_x = ctx->calib.residual_offset_x;
    params.residual_offset_y = ctx->calib.residual_offset_y;
    params.max_distance = (meta->nb_step == 6u) ? MAX_DISTANCE_RANGE : MAX_DISTANCE_PRECISION;

    // prepare inputs
    float_t *tnr_depth = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_DEPTH], resolution);
    CHECK_ALLOC(tnr_depth);

    // prepare outputs
    float_t *depth_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_R2P], resolution);
    float_t *center_x_r2p = NULL;
    if (ctx->request.is_pointcloud_requested) {
        center_x_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_CENTER_X_R2P], resolution);
        CHECK_ALLOC(center_x_r2p);
    }
    float_t *distortion_r2p = NULL;
    if (ctx->request.is_pointcloud_requested) {
        distortion_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_DISTORTION_R2P], resolution);
        CHECK_ALLOC(distortion_r2p);
    }
    bool *validity_r2p = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_R2P], resolution);
    CHECK_ALLOC(depth_r2p);
    CHECK_ALLOC(validity_r2p);

    return vl53l9_algo_radial_to_perp(/* input */
                                      tnr_depth,

                                      /* output */
                                      depth_r2p, center_x_r2p, distortion_r2p, validity_r2p,

                                      /* parameters */
                                      &params, width, height, meta->binning);
}

// predecessors: tnr
static int32_t _process_sharpener(_context_t *ctx, vl53l9_metadata_t *meta) {

    // handle bypass
    if (*ctx->controls.bypass_sharpener_filter) {
        return 0;
    }

    size_t width = (meta->crop_enable != 0u) ? (meta->crop_x_size) : (meta->frame_width);
    size_t height = (meta->crop_enable != 0u) ? (meta->crop_y_size) : (meta->frame_height);

    // prepare parameters
    sharpener_params_t params;
    vl53l9_algo_sharpener_init_default_params(&params);
    params.mode = (*ctx->controls.sharp_optimization == 1u) ? SHARPENER_MODE_OPTIM : SHARPENER_MODE_DOUBLE_SHARP;
    params.max_range_threshold_mm_6_step = 1200.0f;
    params.max_range_threshold_mm_7_step = 600.0f;
    params.signal_threshold_factor = *ctx->controls.sharp_signal_threshold_factor;
    params.recover_mode = *ctx->controls.sharp_recovery_mode;
    params.recovery_signal_threshold_factor = *ctx->controls.sharp_recovery_signal_threshold_factor;

    // prepapre inputs
    float_t *tnr_depth = get_buffer_f32(&ctx->buffers[BUFFER_ID_TNR_DEPTH], width * height);
    float_t *signal_rate = get_buffer_f32(&ctx->buffers[BUFFER_ID_SIGNAL_RATE], width * height);
    float_t *reflectance = get_buffer_f32(&ctx->buffers[BUFFER_ID_REFLECTANCE], width * height);
    float_t *confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_CONFIDENCE], width * height);
    CHECK_ALLOC(tnr_depth);
    CHECK_ALLOC(signal_rate);
    CHECK_ALLOC(reflectance);
    CHECK_ALLOC(confidence);

    // prepare outputs
    float_t *sharpener_score = NULL; // NOTE: not required, should be allocated if needed
    bool *validity_sharpener = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_SHARPENER], width * height);
    CHECK_ALLOC(validity_sharpener);

    return vl53l9_algo_sharpener(/* input */
                                 tnr_depth, signal_rate, reflectance, confidence,

                                 /* output */
                                 validity_sharpener, sharpener_score,

                                 /* parameters */
                                 &params, &ctx->sharpener, width, height, meta->nb_step);
}

static int32_t _process_flying_pixel(_context_t *ctx, vl53l9_metadata_t *meta) {

    // handle bypass
    if (*ctx->controls.bypass_flying_pixel_filter) {
        return 0;
    }

    size_t width = (meta->crop_enable != 0u) ? (meta->crop_x_size) : (meta->frame_width);
    size_t height = (meta->crop_enable != 0u) ? (meta->crop_y_size) : (meta->frame_height);

    // prepare parameters
    flying_pixel_params_t params = { 0 };
    vl53l9_algo_flying_pixel_init_default_params(&params);
    params.depth_th = 300.0f;
    params.min_depth_occurence = 5;

    // prepare inputs
    float_t *depth_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_R2P], width * height);
    float_t *confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_CONFIDENCE], width * height);
    CHECK_ALLOC(depth_r2p);
    CHECK_ALLOC(confidence);

    // prepare outputs
    bool *validity_flying_pixel = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_FLYING_PIXEL], width * height);
    CHECK_ALLOC(validity_flying_pixel);

    return vl53l9_algo_flying_pixel(depth_r2p, confidence,

                                    validity_flying_pixel,

                                    &params, width, height);
}

// predecessors: radial to perp, confidence, reflectance, sharpener, flying_pixel
static int32_t _process_distance_check(_context_t *ctx, vl53l9_metadata_t *meta) {

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // prepare parameters
    bool r2p_algo_bypass = *ctx->controls.bypass_r2p_algo;

    bool r2p_filter = !*ctx->controls.bypass_r2p_filter;
    bool confidence_filter = !*ctx->controls.bypass_confidence_filter;
    bool reflectance_filter = !*ctx->controls.bypass_reflectance_filter;
    bool sharpener_filter = !*ctx->controls.bypass_sharpener_filter;
    bool fp_filter = !*ctx->controls.bypass_flying_pixel_filter;

    // if r2p algo is bypassed, then r2p filter must be bypassed as well since it relies on r2p validity
    if (r2p_algo_bypass) {
        r2p_filter = false;
    }

    const bool dmax_select = false; // TODO: temporary set to false
    const float_t invalid_distance = 12000.0f;
    const bool replace_distance = *ctx->controls.replace_distance;
    const float_t max_distance = (meta->nb_step == 6u) ? (float_t)MAX_DISTANCE_RANGE : (float_t)MAX_DISTANCE_PRECISION;

    // prepare inputs
    float_t *depth_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_R2P], resolution);
    bool *validity_confidence = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_CONFIDENCE], resolution);
    bool *validity_low_refl = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_LOW_REFL], resolution);
    bool *validity_r2p = NULL;
    if (!*ctx->controls.bypass_r2p_algo) {
        validity_r2p = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_R2P], resolution);
        CHECK_ALLOC(validity_r2p);
    }
    bool *validity_sharpener = NULL;
    if (!*ctx->controls.bypass_sharpener_filter) {
        validity_sharpener = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_SHARPENER], resolution);
        CHECK_ALLOC(validity_sharpener);
    }
    bool *validity_flying_pixel = NULL;
    if (!*ctx->controls.bypass_flying_pixel_filter) {
        validity_flying_pixel = get_buffer_bool(&ctx->buffers[BUFFER_ID_VALIDITY_FLYING_PIXEL], resolution);
        CHECK_ALLOC(validity_flying_pixel);
    }
    CHECK_ALLOC(validity_confidence);
    CHECK_ALLOC(validity_low_refl);
    CHECK_ALLOC(depth_r2p);

    // prepare outputs
    float_t *depth_out = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_OUT], resolution);
    uint8_t *status_out = get_buffer_u8(&ctx->buffers[BUFFER_ID_STATUS_OUT], resolution);
    CHECK_ALLOC(depth_out);
    CHECK_ALLOC(status_out);

    return vl53l9_algo_distance_check(/* input */
                                      depth_r2p, (const float_t *)NULL, validity_r2p, validity_confidence,
                                      validity_low_refl, validity_sharpener, validity_flying_pixel,

                                      /* output */
                                      depth_out, status_out,

                                      /* parameters */
                                      resolution, r2p_filter, confidence_filter, reflectance_filter, sharpener_filter,
                                      fp_filter, dmax_select, replace_distance, max_distance, invalid_distance);
}

static int32_t _process_pointcloud(_context_t *ctx, vl53l9_metadata_t *meta) {

    // handle bypass
    if (!ctx->request.is_pointcloud_requested) {
        return 0;
    }

    uint32_t width = (meta->crop_enable != 0u) ? meta->crop_x_size : meta->frame_width;
    uint32_t height = (meta->crop_enable != 0u) ? meta->crop_y_size : meta->frame_height;
    uint32_t resolution = width * height;

    // prepare parameters
    radial_to_perp_params_t params = { 0 };
    vl53l9_algo_radial_to_perp_init_default_params(&params);
    params.residual_offset_x = ctx->calib.residual_offset_x;
    params.residual_offset_y = ctx->calib.residual_offset_y;
    params.max_distance = (meta->nb_step == 6u) ? MAX_DISTANCE_RANGE : MAX_DISTANCE_PRECISION;

    // prepare inputs
    float_t *depth_out = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_OUT], resolution);
    float_t *center_x_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_CENTER_X_R2P], resolution);
    float_t *distortion_r2p = get_buffer_f32(&ctx->buffers[BUFFER_ID_DISTORTION_R2P], resolution);
    float_t *confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_CONFIDENCE], resolution);
    float_t *threshold_confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_THRESHOLD_CONFIDENCE], resolution);
    uint8_t *status_out = get_buffer_u8(&ctx->buffers[BUFFER_ID_STATUS_OUT], resolution);
    CHECK_ALLOC(depth_out);
    CHECK_ALLOC(center_x_r2p);
    CHECK_ALLOC(distortion_r2p);
    CHECK_ALLOC(confidence);
    CHECK_ALLOC(threshold_confidence);
    CHECK_ALLOC(status_out);

    // prepare outputs
    pointcloud_t *pointcloud = get_buffer_pc(&ctx->buffers[BUFFER_ID_POINTCLOUD], resolution);
    CHECK_ALLOC(pointcloud);

    return vl53l9_algo_pointcloud(/* input */
                                  depth_out, center_x_r2p, distortion_r2p, confidence, threshold_confidence, status_out,

                                  /* output */
                                  (float_t *)pointcloud,

                                  /* parameters */
                                  &params, width, height, meta->binning);
}

static int32_t _process_depth16(_context_t *ctx, vl53l9_metadata_t *meta) {

    // handle bypass
    if (!ctx->request.is_depth16_requested) {
        return 0;
    }

    uint32_t resolution = (meta->crop_enable != 0u) ? ((uint32_t)meta->crop_x_size * (uint32_t)meta->crop_y_size)
                                                    : ((uint32_t)meta->frame_width * (uint32_t)meta->frame_height);

    // prepare parameters
    depth16_params_t params;
    vl53l9_algo_depth16_init_default_params(&params);
    params.format = (depth16_format_e)*ctx->controls.depth16_format;

    // prepare inputs
    float_t *depth_out = get_buffer_f32(&ctx->buffers[BUFFER_ID_DEPTH_OUT], resolution);
    uint8_t *status_out = get_buffer_u8(&ctx->buffers[BUFFER_ID_STATUS_OUT], resolution);
    float_t *confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_CONFIDENCE], resolution);
    float_t *threshold_confidence = get_buffer_f32(&ctx->buffers[BUFFER_ID_THRESHOLD_CONFIDENCE], resolution);
    CHECK_ALLOC(depth_out);
    CHECK_ALLOC(status_out);
    CHECK_ALLOC(confidence);
    CHECK_ALLOC(threshold_confidence);

    // prepare outputs
    uint16_t *depth16_out = get_buffer_u16(&ctx->buffers[BUFFER_ID_DEPTH16_OUT], resolution);
    CHECK_ALLOC(depth16_out);

    return vl53l9_algo_depth16(/* input */
                               depth_out, status_out, confidence, threshold_confidence,

                               /* output */
                               depth16_out,

                               /* parameters */
                               &params, resolution);
}
