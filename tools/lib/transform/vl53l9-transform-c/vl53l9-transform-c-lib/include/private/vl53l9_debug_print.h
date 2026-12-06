/**
 ******************************************************************************
 * @file    vl53l9_debug_print.h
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

#if VL53L9_TRANSFORM_DEBUG == 1
#include <stdio.h>
#define DEBUG_PRINT(fmt, ...) printf("DEBUG: %s:%u: " fmt "\n", __func__, __LINE__, ##__VA_ARGS__)
#else
#define DEBUG_PRINT(fmt, ...) // Do nothing if the flag is not set
#endif
