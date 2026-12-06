/**
 ******************************************************************************
 * @file    vl53l9_platform.c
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

#include "stm32n6xx_hal.h"

#include "vl53l9.h"
#include "vl53l9_interface.h"
#include "vl53l9_platform.h"

#include <string.h>

static int _i3c_read(void *const p_dev, I3C_PrivateTypeDef *aPrivateDescriptor, I3C_XferTypeDef *aContextBuffers);
static int _i3c_write(void *const p_dev, I3C_PrivateTypeDef *aPrivateDescriptor, I3C_XferTypeDef *aContextBuffers);

_Static_assert(__SCB_DCACHE_LINE_SIZE == 32U, "Review DMA storage alignment for this cache line size");

typedef struct {
    /* Each DMA source word owns a complete cache line. */
    _Alignas(32) uint32_t control[2][8];
    uint32_t status[2];
    uint8_t address[2];
    I3C_PrivateTypeDef descriptors[2];
    I3C_XferTypeDef contexts[2];
    bool in_call;
    uint8_t *rx_buffer;
    uint32_t rx_capacity;
    bool rx_prepared, rx_pending, rx_started;
} i3c_transfer_storage_t;

static i3c_transfer_storage_t g_i3c_transfer_storage[2];
static int _i3c_read_async(void *const p_dev, i3c_transfer_storage_t *storage);

static bool _i3c_dma_idle(const DMA_HandleTypeDef *dma) {
    return dma == NULL || (dma->Instance != NULL && HAL_DMA_GetState(dma) == HAL_DMA_STATE_READY &&
                           (dma->Instance->CCR & DMA_CCR_EN) == 0U);
}

static i3c_transfer_storage_t *_i3c_acquire(I3C_HandleTypeDef *hi3c, bool finish_rx) {
    i3c_transfer_storage_t *storage;
    if (hi3c == NULL) {
        return NULL;
    }
    if (hi3c->Instance == I3C1) {
        storage = &g_i3c_transfer_storage[0];
    } else if (hi3c->Instance == I3C2) {
        storage = &g_i3c_transfer_storage[1];
    } else {
        return NULL;
    }

    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    HAL_I3C_StateTypeDef state = HAL_I3C_GetState(hi3c);
    /* READY alone does not prove that all DMA completion/abort callbacks have finished. */
    bool idle = !storage->in_call && (!storage->rx_pending || finish_rx) &&
                (state == HAL_I3C_STATE_READY || state == HAL_I3C_STATE_LISTEN) &&
                _i3c_dma_idle(hi3c->hdmacr) && _i3c_dma_idle(hi3c->hdmarx) &&
                _i3c_dma_idle(hi3c->hdmatx) && _i3c_dma_idle(hi3c->hdmasr) &&
                (hi3c->Instance->CFGR &
                 (I3C_CFGR_CDMAEN | I3C_CFGR_RXDMAEN | I3C_CFGR_TXDMAEN | I3C_CFGR_SDMAEN)) == 0U;
    if (idle) {
        storage->in_call = true;
    }
    __set_PRIMASK(primask);
    return idle ? storage : NULL;
}

static void _i3c_release_call(i3c_transfer_storage_t *storage) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    /* Async metadata remains reserved by the HAL/DMA idle gate after this function returns. */
    storage->in_call = false;
    __set_PRIMASK(primask);
}

int platform_i3c_dma_rx_prepare(void *const p_dev, uint8_t *buffer, uint32_t capacity) {
    vl53l9_device_t *device = (vl53l9_device_t *)p_dev;
    if (device == NULL || !(device->bus_type & PLATFORM_BUS_I3C) || buffer == NULL || capacity == 0U ||
        capacity > INT32_MAX || (capacity & (__SCB_DCACHE_LINE_SIZE - 1U)) != 0U ||
        ((uintptr_t)buffer & (__SCB_DCACHE_LINE_SIZE - 1U)) != 0U ||
        (uintptr_t)buffer > UINTPTR_MAX - capacity) {
        return VL53L9_ERROR_INVALID_PARAM;
    }
    i3c_transfer_storage_t *storage = _i3c_acquire((I3C_HandleTypeDef *)device->bus, false);
    if (storage == NULL) {
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    /* Transfer the entire exclusive allocation, including the DSS/status boundary line. */
    SCB_CleanInvalidateDCache_by_Addr(buffer, (int32_t)capacity);
    storage->rx_buffer = buffer;
    storage->rx_capacity = capacity;
    storage->rx_prepared = true;
    storage->rx_started = false;
    _i3c_release_call(storage);
    return VL53L9_ERROR_NONE;
}

int platform_i3c_dma_rx_finish(void *const p_dev, bool completed) {
    vl53l9_device_t *device = (vl53l9_device_t *)p_dev;
    if (device == NULL || !(device->bus_type & PLATFORM_BUS_I3C)) {
        return VL53L9_ERROR_INVALID_PARAM;
    }
    I3C_HandleTypeDef *hi3c = (I3C_HandleTypeDef *)device->bus;
    i3c_transfer_storage_t *storage = _i3c_acquire(hi3c, true);
    if (storage == NULL) {
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    int ret = VL53L9_ERROR_INVALID_STATE;
    if (storage->rx_pending || (storage->rx_prepared && !completed)) {
        bool valid = completed && storage->rx_started && hi3c->ErrorCode == HAL_I3C_ERROR_NONE &&
                     (hi3c->hdmacr == NULL || hi3c->hdmacr->ErrorCode == HAL_DMA_ERROR_NONE) &&
                     (hi3c->hdmarx == NULL || hi3c->hdmarx->ErrorCode == HAL_DMA_ERROR_NONE);
        /* Never clean after RX: doing so could overwrite new DMA data with a stale CPU line. */
        if (storage->rx_pending) {
            SCB_InvalidateDCache_by_Addr(storage->rx_buffer, (int32_t)storage->rx_capacity);
        }
        storage->rx_pending = false;
        storage->rx_prepared = false;
        storage->rx_started = false;
        storage->rx_buffer = NULL;
        storage->rx_capacity = 0;
        ret = valid ? VL53L9_ERROR_NONE : VL53L9_ERROR_INVALID_OPERATION;
    }
    _i3c_release_call(storage);
    return ret;
}

int vl53l9_read(void *const p_dev, uint16_t address, uint8_t *p_values, uint32_t size) {

    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if ((p_device == NULL) || (p_values == NULL) || (size == 0)) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[2];
        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;

        uint32_t cb[2];
        uint32_t sb[2];
        I3C_PrivateTypeDef pd[2] = { { p_device->address, { data_write, 2 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
                                     { p_device->address, { NULL, 0 }, { p_values, size }, HAL_I3C_DIRECTION_READ } };
        I3C_XferTypeDef ctxtb[2] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 2 }, { NULL, 0 } },
                                     { { &cb[1], 1 }, { &sb[1], 1 }, { NULL, 0 }, { p_values, size } } };

        ret = _i3c_read(p_device, pd, ctxtb);
        return ret;
    }

    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_read_async(void *const p_dev, uint16_t address, volatile uint8_t *p_values, uint32_t size) {

    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL || p_values == NULL || size == 0) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        i3c_transfer_storage_t *storage = _i3c_acquire((I3C_HandleTypeDef *)p_device->bus, false);
        if (storage == NULL) {
            return VL53L9_ERROR_INVALID_OPERATION;
        }
        if (!storage->rx_prepared || (uint8_t *)p_values != storage->rx_buffer || size > storage->rx_capacity) {
            _i3c_release_call(storage);
            return VL53L9_ERROR_INVALID_PARAM;
        }
        storage->address[0] = (address >> 8) & 0xFF;
        storage->address[1] = address & 0xFF;
        storage->descriptors[0] = (I3C_PrivateTypeDef){
            p_device->address, { storage->address, 2 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE };
        storage->descriptors[1] = (I3C_PrivateTypeDef){
            p_device->address, { NULL, 0 }, { (uint8_t *)p_values, size }, HAL_I3C_DIRECTION_READ };
        storage->contexts[0] = (I3C_XferTypeDef){
            { storage->control[0], 1 }, { &storage->status[0], 1 }, { storage->address, 2 }, { NULL, 0 } };
        storage->contexts[1] = (I3C_XferTypeDef){
            { storage->control[1], 1 }, { &storage->status[1], 1 }, { NULL, 0 }, { (uint8_t *)p_values, size } };

        int ret = _i3c_read_async(p_device, storage);
        _i3c_release_call(storage);
        return ret;
    }

    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_read8(void *const p_dev, uint16_t address, uint8_t *p_value) {

    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL || p_value == NULL) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[2];
        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;

        uint32_t cb[2];
        uint32_t sb[2];

        I3C_PrivateTypeDef pd[2] = { { p_device->address, { data_write, 2 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
                                     { p_device->address, { NULL, 0 }, { p_value, 1 }, HAL_I3C_DIRECTION_READ } };
        I3C_XferTypeDef ctxtb[2] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 2 }, { NULL, 0 } },
                                     { { &cb[1], 1 }, { &sb[1], 1 }, { NULL, 0 }, { p_value, 1 } } };

        return _i3c_read(p_device, pd, ctxtb);
    }

    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_read16(void *const p_dev, uint16_t address, uint16_t *p_value) {

    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL || p_value == NULL) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[2];
        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;

        uint32_t cb[2];
        uint32_t sb[2];

        I3C_PrivateTypeDef pd[2] = {
            { p_device->address, { data_write, 2 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
            { p_device->address, { NULL, 0 }, { (uint8_t *)p_value, 2 }, HAL_I3C_DIRECTION_READ }
        };
        I3C_XferTypeDef ctxtb[2] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 2 }, { NULL, 0 } },
                                     { { &cb[1], 1 }, { &sb[1], 1 }, { NULL, 0 }, { (uint8_t *)p_value, 2 } } };

        return _i3c_read(p_device, pd, ctxtb);
    }

    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_read32(void *const p_dev, uint16_t address, uint32_t *p_value) {

    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL || p_value == NULL) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[2];
        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;

        uint32_t cb[2];
        uint32_t sb[2];

        I3C_PrivateTypeDef pd[2] = {
            { p_device->address, { data_write, 2 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
            { p_device->address, { NULL, 0 }, { (uint8_t *)p_value, 4 }, HAL_I3C_DIRECTION_READ }
        };
        I3C_XferTypeDef ctxtb[2] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 2 }, { NULL, 0 } },
                                     { { &cb[1], 1 }, { &sb[1], 1 }, { NULL, 0 }, { (uint8_t *)p_value, 4 } } };

        return _i3c_read(p_device, pd, ctxtb);
    }

    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_write(void *const p_dev, uint16_t address, uint8_t *p_values, uint32_t size) {

    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;
    uint8_t data_write[2 + size];

    if (p_device == NULL || p_values == NULL || size == 0) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;
        memcpy(&data_write[2], p_values, size);

        uint32_t cb[1];
        uint32_t sb[1];
        I3C_PrivateTypeDef pd[1] = {
            { p_device->address, { data_write, sizeof(data_write) }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
        };
        I3C_XferTypeDef ctxtb[1] = {
            { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, sizeof(data_write) }, { NULL, 0 } }
        };

        return _i3c_write(p_device, pd, ctxtb);
    }
    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_write8(void *const p_dev, uint16_t address, uint8_t value) {

    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[3];

        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;
        data_write[2] = value & 0xFF;

        uint32_t cb[1];
        uint32_t sb[1];
        I3C_PrivateTypeDef pd[1] = {
            { p_device->address, { data_write, 3 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
        };
        I3C_XferTypeDef ctxtb[1] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 3 }, { NULL, 0 } } };
        return _i3c_write(p_device, pd, ctxtb);
    }

    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_write16(void *const p_dev, uint16_t address, uint16_t value) {

    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[4];

        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;
        data_write[2] = (value >> 0) & 0xFF;
        data_write[3] = (value >> 8) & 0xFF;

        uint32_t cb[1];
        uint32_t sb[1];
        I3C_PrivateTypeDef pd[1] = {
            { p_device->address, { data_write, 4 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
        };
        I3C_XferTypeDef ctxtb[1] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 4 }, { NULL, 0 } } };
        ret = _i3c_write(p_device, pd, ctxtb);
        return ret;
    }
    return VL53L9_ERROR_INVALID_STATE;
}

int vl53l9_write32(void *const p_dev, uint16_t address, uint32_t value) {

    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    if (p_device == NULL) {
        return VL53L9_ERROR_INVALID_PARAM;
    }

    if (p_device->bus_type & PLATFORM_BUS_I3C) {
        uint8_t data_write[6];

        data_write[0] = (address >> 8) & 0xFF;
        data_write[1] = address & 0xFF;
        data_write[2] = (value >> 0) & 0xFF;
        data_write[3] = (value >> 8) & 0xFF;
        data_write[4] = (value >> 16) & 0xFF;
        data_write[5] = (value >> 24) & 0xFF;

        uint32_t cb[1];
        uint32_t sb[1];
        I3C_PrivateTypeDef pd[1] = {
            { p_device->address, { data_write, 6 }, { NULL, 0 }, HAL_I3C_DIRECTION_WRITE },
        };
        I3C_XferTypeDef ctxtb[1] = { { { &cb[0], 1 }, { &sb[0], 1 }, { data_write, 6 }, { NULL, 0 } } };
        ret = _i3c_write(p_device, pd, ctxtb);
        return ret;
    }
    return VL53L9_ERROR_INVALID_STATE;
}

static int _i3c_read(void *const p_dev, I3C_PrivateTypeDef *aPrivateDescriptor, I3C_XferTypeDef *aContextBuffers) {

    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    I3C_HandleTypeDef *p_hi3c = (I3C_HandleTypeDef *)p_device->bus;
    i3c_transfer_storage_t *storage = _i3c_acquire(p_hi3c, false);
    if (storage == NULL) {
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    uint32_t option = (p_device->bus_property & PLATFORM_BUS_PROPERTY_I3C_LEGACY) ? I2C_PRIVATE_WITHOUT_ARB_STOP
                                                                                  : I3C_PRIVATE_WITHOUT_ARB_RESTART;

    if (ret == VL53L9_ERROR_NONE) {
        if (HAL_I3C_AddDescToFrame(p_hi3c, NULL, &aPrivateDescriptor[0], &aContextBuffers[0],
                                   aContextBuffers[0].CtrlBuf.Size, option) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }

    if (ret == VL53L9_ERROR_NONE) {
        if (HAL_I3C_Ctrl_Transmit(p_hi3c, &aContextBuffers[0], 100) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
        while ((HAL_I3C_GetState(p_hi3c) != HAL_I3C_STATE_READY) &&
               (HAL_I3C_GetState(p_hi3c) != HAL_I3C_STATE_LISTEN)) {
        }
    }
    if (ret == VL53L9_ERROR_NONE) {
        option = (p_device->bus_property & PLATFORM_BUS_PROPERTY_I3C_LEGACY) ? I2C_PRIVATE_WITHOUT_ARB_STOP
                                                                             : I3C_PRIVATE_WITHOUT_ARB_STOP;
        if (HAL_I3C_AddDescToFrame(p_hi3c, NULL, &aPrivateDescriptor[1], &aContextBuffers[1],
                                   aContextBuffers[1].CtrlBuf.Size, option) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }
    if (ret == VL53L9_ERROR_NONE) {
        if ((HAL_I3C_Ctrl_Receive(p_hi3c, &aContextBuffers[1], 100)) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }
    if (ret != VL53L9_ERROR_NONE) {
        ret = VL53L9_ERROR_INVALID_OPERATION;
    }

    _i3c_release_call(storage);
    return ret;
}

static int _i3c_read_async(void *const p_dev, i3c_transfer_storage_t *storage) {

    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;
    I3C_PrivateTypeDef *aPrivateDescriptor = storage->descriptors;
    I3C_XferTypeDef *aContextBuffers = storage->contexts;

    I3C_HandleTypeDef *p_hi3c = (I3C_HandleTypeDef *)p_device->bus;
    uint32_t option = (p_device->bus_property & PLATFORM_BUS_PROPERTY_I3C_LEGACY) ? I2C_PRIVATE_WITHOUT_ARB_STOP
                                                                                  : I3C_PRIVATE_WITHOUT_ARB_RESTART;

    if (ret == VL53L9_ERROR_NONE) {
        if (HAL_I3C_AddDescToFrame(p_hi3c, NULL, &aPrivateDescriptor[0], &aContextBuffers[0],
                                   aContextBuffers[0].CtrlBuf.Size, option) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }

    if (ret == VL53L9_ERROR_NONE) {
        if (HAL_I3C_Ctrl_Transmit(p_hi3c, &aContextBuffers[0], 100) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
        while ((HAL_I3C_GetState(p_hi3c) != HAL_I3C_STATE_READY) &&
               (HAL_I3C_GetState(p_hi3c) != HAL_I3C_STATE_LISTEN)) {
        }
    }
    if (ret == VL53L9_ERROR_NONE) {
        option = (p_device->bus_property & PLATFORM_BUS_PROPERTY_I3C_LEGACY) ? I2C_PRIVATE_WITH_ARB_RESTART
                                                                             : I3C_PRIVATE_WITHOUT_ARB_STOP;
        if (HAL_I3C_AddDescToFrame(p_hi3c, NULL, &aPrivateDescriptor[1], &aContextBuffers[1],
                                   aContextBuffers[1].CtrlBuf.Size, option) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }
    if (ret == VL53L9_ERROR_NONE) {
        /* force flush so that DMA reads the correct value from RAM */
        SCB_CleanDCache_by_Addr((uint32_t *)aContextBuffers[1].CtrlBuf.pBuffer,
                                __SCB_DCACHE_LINE_SIZE);
        /* Even a failed start can leave DMA active; retain cache ownership until explicit finish. */
        storage->rx_pending = true;
        if ((HAL_I3C_Ctrl_Receive_DMA(p_hi3c, &aContextBuffers[1])) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
        storage->rx_started = ret == VL53L9_ERROR_NONE;
    }
    if (ret != VL53L9_ERROR_NONE) {
        ret = VL53L9_ERROR_INVALID_OPERATION;
    }

    return ret;
}

static int _i3c_write(void *const p_dev, I3C_PrivateTypeDef *aPrivateDescriptor, I3C_XferTypeDef *aContextBuffers) {

    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;

    I3C_HandleTypeDef *p_hi3c = (I3C_HandleTypeDef *)p_device->bus;
    i3c_transfer_storage_t *storage = _i3c_acquire(p_hi3c, false);
    if (storage == NULL) {
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    uint32_t option = (p_device->bus_property & PLATFORM_BUS_PROPERTY_I3C_LEGACY) ? I2C_PRIVATE_WITHOUT_ARB_STOP
                                                                                  : I3C_PRIVATE_WITHOUT_ARB_STOP;

    if (ret == VL53L9_ERROR_NONE) {
        if (HAL_I3C_AddDescToFrame(p_hi3c, NULL, &aPrivateDescriptor[0], &aContextBuffers[0],
                                   aContextBuffers[0].CtrlBuf.Size, option) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }
    if (ret == VL53L9_ERROR_NONE) {
        if (HAL_I3C_Ctrl_Transmit(p_hi3c, &aContextBuffers[0], 100) != HAL_OK) {
            ret = VL53L9_ERROR_INTERNAL;
        }
    }
    if (ret != VL53L9_ERROR_NONE) {
        ret = VL53L9_ERROR_INVALID_OPERATION;
    }
    _i3c_release_call(storage);
    return ret;
}

int vl53l9_wait_ms(void *const p_dev, uint32_t delay_ms) {
    (void)p_dev;
    HAL_Delay(delay_ms);
    return 0;
}

int vl53l9_get_config_vddio(void *const p_dev, vl53l9_vddio_t *voltage) {
    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;
    *voltage = p_device->vddio;
    return ret;
}

int vl53l9_get_config_vdda(void *const p_dev, vl53l9_vdda_t *voltage) {
    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;
    *voltage = p_device->vdda;
    return ret;
}

int vl53l9_get_config_ext_clock(void *const p_dev, uint32_t *ext_clock) {
    int ret = VL53L9_ERROR_NONE;
    vl53l9_device_t *p_device = (vl53l9_device_t *)p_dev;
    *ext_clock = p_device->ext_clock;
    return ret;
}
