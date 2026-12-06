/**
 ******************************************************************************
 * @file    vl53l9_strings.h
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

#include "transform.h"

#define CTRL_BYPASS_TNR_ALGO_NAME            "bypass-tnr-algo"
#define CTRL_BYPASS_R2P_ALGO_NAME            "bypass-r2p-algo"
#define CTRL_BYPASS_R2P_FILTER_NAME          "bypass-r2p-filter"
#define CTRL_BYPASS_CONFIDENCE_FILTER_NAME   "bypass-conf-filter"
#define CTRL_BYPASS_REFLECTANCE_FILTER_NAME  "bypass-refl-filter"
#define CTRL_BYPASS_SHARPENER_FILTER_NAME    "bypass-sharpener-filter"
#define CTRL_BYPASS_FLYING_PIXEL_FILTER_NAME "bypass-fp-filter"
#define CTRL_CALIB_BUFFER_NAME               "calib-buffer"
#define CTRL_COVER_GLASS_NAME                "cover-glass"
#define CTRL_TNR_RESET_MEMORY_NAME           "tnr-reset-memory"
#define CTRL_TNR_MAX_COUNTER_NAME            "tnr-max-counter"
#define CTRL_MINIMUM_REFLECTANCE_NAME        "minimum-reflectance"
#define CTRL_CONF_THRESHOLD_SCALER_NAME      "conf-threshold-scaler"
#define CTRL_CONF_THRESHOLD_SCALER_CG_NAME   "conf-threshold-scaler-cover-glass"
#define CTRL_SHARP_OPTIMIZATION_NAME         "sharp-optimization"
#define CTRL_SHARP_SIGNAL_THRESHOLD_NAME     "sharp-signal-threshold-factor"
#define CTRL_SHARP_RECOVERY_MODE_NAME        "sharp-recovery-mode"
#define CTRL_SHARP_RECOVERY_SIGNAL_NAME      "sharp-recovery-signal-threshold-factor"
#define CTRL_REPLACE_DISTANCE_NAME           "replace-distance"
#define CTRL_DEPTH16_FORMAT_NAME             "depth16-format"

#if (VL53L9_TRANSFORM_DEBUG == 1) || (VL53L9_TRANSFORM_LIGHT == 0)
#define CTRL_BYPASS_TNR_ALGO_DESCRIPTION            "Bypasses the temporal noise reduction stage."
#define CTRL_BYPASS_R2P_ALGO_DESCRIPTION            "Bypasses the radial-to-perpendicular conversion stage."
#define CTRL_BYPASS_R2P_FILTER_DESCRIPTION          "Disables the radial-to-perpendicular validity filter in the final stage."
#define CTRL_BYPASS_CONFIDENCE_FILTER_DESCRIPTION   "Disables the confidence-based validity filter in the final stage."
#define CTRL_BYPASS_REFLECTANCE_FILTER_DESCRIPTION  "Disables the reflectance-based validity filter in the final stage."
#define CTRL_BYPASS_SHARPENER_FILTER_DESCRIPTION    "Disables the sharpener-based validity filter in the final stage."
#define CTRL_BYPASS_FLYING_PIXEL_FILTER_DESCRIPTION "Disables the flying-pixel validity filter in the final stage."
#define CTRL_CALIB_BUFFER_DESCRIPTION               "Pointer to the buffer storing calibration data (mandatory)."
#define CTRL_COVER_GLASS_DESCRIPTION                "Enables cover-glass compensation."
#define CTRL_TNR_RESET_MEMORY_DESCRIPTION           "Resets temporal noise-reduction history at the next process call."
#define CTRL_TNR_MAX_COUNTER_DESCRIPTION            "Sets the maximum temporal noise-reduction gain."
#define CTRL_MINIMUM_REFLECTANCE_DESCRIPTION        "Sets the lowest allowed reflectance in percent."
#define CTRL_CONF_THRESHOLD_SCALER_DESCRIPTION      "Scales the confidence threshold."
#define CTRL_CONF_THRESHOLD_SCALER_CG_DESCRIPTION   "Scales the cover-glass confidence threshold contribution."
#define CTRL_SHARP_OPTIMIZATION_DESCRIPTION \
    "Selects sharpener optimization mode: 1 for single sharp, 2 for double combined sharp."
#define CTRL_SHARP_SIGNAL_THRESHOLD_DESCRIPTION "Sets the sharpener signal threshold factor."
#define CTRL_SHARP_RECOVERY_MODE_DESCRIPTION    "Enables sharpener recovery mode."
#define CTRL_SHARP_RECOVERY_SIGNAL_DESCRIPTION  "Sets the sharpener recovery signal threshold factor."
#define CTRL_REPLACE_DISTANCE_DESCRIPTION       "Replaces invalid distances when DMax replacement is disabled."
#define CTRL_DEPTH16_FORMAT_DESCRIPTION                                                                              \
    "Selects the Depth16 confidence format : 0 for linear scaling of confidence, 1 for 3DMax standardised depth16 "  \
    "confidence, with a linear scaling from float to confidence and 2 values reserved for filter status, and 2 for " \
    "3DMax custom depth16 confidence format where all values represent filter status combinations."
#else
#define CTRL_BYPASS_TNR_ALGO_DESCRIPTION            ""
#define CTRL_BYPASS_R2P_ALGO_DESCRIPTION            ""
#define CTRL_BYPASS_R2P_FILTER_DESCRIPTION          ""
#define CTRL_BYPASS_CONFIDENCE_FILTER_DESCRIPTION   ""
#define CTRL_BYPASS_REFLECTANCE_FILTER_DESCRIPTION  ""
#define CTRL_BYPASS_SHARPENER_FILTER_DESCRIPTION    ""
#define CTRL_BYPASS_FLYING_PIXEL_FILTER_DESCRIPTION ""
#define CTRL_CALIB_BUFFER_DESCRIPTION               ""
#define CTRL_COVER_GLASS_DESCRIPTION                ""
#define CTRL_TNR_RESET_MEMORY_DESCRIPTION           ""
#define CTRL_TNR_MAX_COUNTER_DESCRIPTION            ""
#define CTRL_MINIMUM_REFLECTANCE_DESCRIPTION        ""
#define CTRL_CONF_THRESHOLD_SCALER_DESCRIPTION      ""
#define CTRL_CONF_THRESHOLD_SCALER_CG_DESCRIPTION   ""
#define CTRL_SHARP_OPTIMIZATION_DESCRIPTION         ""
#define CTRL_SHARP_SIGNAL_THRESHOLD_DESCRIPTION     ""
#define CTRL_SHARP_RECOVERY_MODE_DESCRIPTION        ""
#define CTRL_SHARP_RECOVERY_SIGNAL_DESCRIPTION      ""
#define CTRL_REPLACE_DISTANCE_DESCRIPTION           ""
#define CTRL_DEPTH16_FORMAT_DESCRIPTION             ""
#endif

#define STREAM_RAW_NAME         "raw"
#define STREAM_DEPTH_NAME       "depth"
#define STREAM_AMPLITUDE_NAME   "amplitude"
#define STREAM_AMBIENT_NAME     "ambient"
#define STREAM_CONFIDENCE_NAME  "confidence"
#define STREAM_REFLECTANCE_NAME "reflectance"
#define STREAM_STATUS_NAME      "status"

#if (VL53L9_TRANSFORM_DEBUG == 1) || (VL53L9_TRANSFORM_LIGHT == 0)
#define STREAM_RAW_DESCRIPTION         "Raw input stream from sensor"
#define STREAM_DEPTH_DESCRIPTION       "Depth stream containing calibrated depth data"
#define STREAM_AMPLITUDE_DESCRIPTION   "Amplitude stream containing amplitude data"
#define STREAM_AMBIENT_DESCRIPTION     "Ambient stream containing ambient light data"
#define STREAM_CONFIDENCE_DESCRIPTION  "Confidence stream containing confidence data"
#define STREAM_REFLECTANCE_DESCRIPTION "Reflectance stream containing reflectance data"
#define STREAM_STATUS_DESCRIPTION      "Status stream containing per-pixel filter status information"
#else
#define STREAM_RAW_DESCRIPTION         ""
#define STREAM_DEPTH_DESCRIPTION       ""
#define STREAM_AMPLITUDE_DESCRIPTION   ""
#define STREAM_AMBIENT_DESCRIPTION     ""
#define STREAM_CONFIDENCE_DESCRIPTION  ""
#define STREAM_REFLECTANCE_DESCRIPTION ""
#define STREAM_STATUS_DESCRIPTION      ""
#endif
