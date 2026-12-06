/**
 ******************************************************************************
 * @file    vl53l9_metadata.c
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

#include "vl53l9_metadata.h"

#include <string.h>

void vl53l9_extract_metadata(uint8_t *buffer, size_t size, vl53l9_metadata_t *metadata) {
    size_t offset = size - sizeof(vl53l9_metadata_t);
    (void)memcpy(metadata, &buffer[offset], sizeof(vl53l9_metadata_t));
}
