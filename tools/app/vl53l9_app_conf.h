/**
 ******************************************************************************
 * @file    vl53l9_app_conf.h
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

#include "main.h"

#ifndef VL53L9_APP_CONF_H
#define VL53L9_APP_CONF_H

#ifndef CONF_DEVICE_ID
#define CONF_DEVICE_ID (0) /**< select device entry in hardware descriptor array (see vl53l9_device_conf.c) */
#endif /* CONF_DEVICE_ID */

#ifndef CONF_SHARED_I3C_BUS
#define CONF_SHARED_I3C_BUS (1) /**< set to 1 if multiple devices share the same I3C bus */
#endif /* CONF_SHARED_I3C_BUS */

#ifndef CONF_USECASE
#define CONF_USECASE (VL53L9_USECASE_AR_PRECISION) /**< select ranging profile to be applied (see vl53l9_utils.h) */
#endif /* CONF_USECASE */

#ifndef CONF_PRINT_FRAME
#define CONF_PRINT_FRAME (0) /**< set to 1 to enable printing of the frame through ASCII characters */
#endif /* CONF_PRINT_FRAME */

#ifndef CONF_DEPTH_VALIDATION
#define CONF_DEPTH_VALIDATION (1) /**< ranging_i3c: print processed center/3x3 depth once per second; set 0 to disable */
#endif /* CONF_DEPTH_VALIDATION */

#ifndef CONF_DISPLAY_FRAME
#if defined(STM32N657xx) && !defined(USE_STM32N6XX_NUCLEO) // TODO: check against STM32N6_DK symbol
#define CONF_DISPLAY_FRAME (1)
#else
#define CONF_DISPLAY_FRAME (0)
#endif
#endif /* CONF_DISPLAY_FRAME */

#ifndef CONF_REFLECTANCE
#if (CONF_DISPLAY_FRAME == 1)
#define CONF_REFLECTANCE (1)
#else
#define CONF_REFLECTANCE (0)
#endif /* CONF_DISPLAY_FRAME == 1 */
#endif /* CONF_REFLECTANCE */

#if (CONF_DISPLAY_FRAME == 1)
#define CONF_LAYER_SCALER (5)
#define CONF_LAYER_ALPHA (255) /**< alpha value for the display layer (range: 0-255) */
#define CONF_LAYER_X_MAX_SIZE (108 * CONF_LAYER_SCALER)
#define CONF_LAYER_Y_MAX_SIZE (84 * CONF_LAYER_SCALER)
#define CONF_LAYER_X_MARGIN (120)
#define CONF_LAYER_Y_MARGIN (25)
#endif /* CONF_DISPLAY_FRAME */

#endif /* VL53L9_APP_CONF_H */
