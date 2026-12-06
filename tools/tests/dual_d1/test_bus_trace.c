#include "d1_bus_trace.h"
#include "bus_trace/main.h"

#include <assert.h>
#include <string.h>

I3C_TypeDef test_i3c1, test_i3c2;
static uint32_t tick = 100;
static uint32_t next_error;
static HAL_StatusTypeDef next_rc, next_add_rc;

uint32_t HAL_GetTick(void) {
    return tick;
}

HAL_StatusTypeDef __wrap_HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *, const I3C_CCCTypeDef *,
    const I3C_PrivateTypeDef *, I3C_XferTypeDef *, uint8_t, uint32_t);
HAL_StatusTypeDef __wrap_HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);
HAL_StatusTypeDef __wrap_HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);

HAL_StatusTypeDef __real_HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *bus, const I3C_CCCTypeDef *ccc,
    const I3C_PrivateTypeDef *desc, I3C_XferTypeDef *xfer, uint8_t count, uint32_t option) {
    assert(ccc == NULL && count == 1 && desc->TargetAddr <= 0x7f);
    assert(option == I2C_PRIVATE_WITHOUT_ARB_STOP || option == I3C_PRIVATE_WITHOUT_ARB_STOP);
    if (next_add_rc != HAL_OK) return next_add_rc;
    xfer->CtrlBuf.pBuffer[0] = 0x12345678;
    bus->ErrorCode = 0;
    bus->TxXferCount = desc->TxBuf.Size;
    bus->RxXferCount = desc->RxBuf.Size;
    return HAL_OK;
}

static HAL_StatusTypeDef finish(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer, uint32_t timeout) {
    assert(timeout == 100);
    bus->ErrorCode = next_error;
    bus->Instance->SER = next_error & (I3C_SER_ANACK | I3C_SER_DNACK);
    bus->Instance->EVR = 0;
    if (next_rc == HAL_OK) bus->TxXferCount = bus->RxXferCount = 0;
    xfer->CtrlBuf.pBuffer++; /* The installed polling calls advance this pointer. */
    ++tick;
    return next_rc;
}

HAL_StatusTypeDef __real_HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer, uint32_t timeout) {
    return finish(bus, xfer, timeout);
}

HAL_StatusTypeDef __real_HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer, uint32_t timeout) {
    return finish(bus, xfer, timeout);
}

static void transfer(I3C_HandleTypeDef *bus, uint8_t addr, uint16_t reg, uint32_t length, bool rx, uint32_t option) {
    uint8_t bytes[2] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    uint32_t ctrl = 0;
    I3C_PrivateTypeDef desc = {addr, {bytes, rx ? 0U : length}, {bytes, rx ? length : 0U},
                              rx ? HAL_I3C_DIRECTION_READ : HAL_I3C_DIRECTION_WRITE};
    I3C_XferTypeDef xfer = {{&ctrl, 1}, {NULL, 0}, desc.TxBuf, desc.RxBuf};
    assert(__wrap_HAL_I3C_AddDescToFrame(bus, NULL, &desc, &xfer, 1, option) == next_add_rc);
    if (next_add_rc != HAL_OK) return;
    if (rx) {
        assert(__wrap_HAL_I3C_Ctrl_Receive(bus, &xfer, 100) == next_rc);
    } else {
        assert(__wrap_HAL_I3C_Ctrl_Transmit(bus, &xfer, 100) == next_rc);
    }
}

int main(int argc, char **argv) {
    assert(argc == 2);
    I3C_HandleTypeDef bus = {.Instance = I3C1, .State = HAL_I3C_STATE_READY};
    bus.Instance->CFGR = 0x77;
    bus.Instance->TIMINGR0 = 0x11;
    bus.Instance->TIMINGR1 = 0x33;
    d1_bus_trace_begin();
    const uint32_t legacy = I2C_PRIVATE_WITHOUT_ARB_STOP;
    next_rc = HAL_ERROR;
    next_error = HAL_I3C_ERROR_ADDRESS_NACK;
    transfer(&bus, 0x29, 0, 0, false, legacy);
    transfer(&bus, 0x2a, 0, 0, false, legacy);
    if (!strcmp(argv[1], "tx_first")) {
        next_error = HAL_I3C_ERROR_ADDRESS_NACK | HAL_I3C_ERROR_SIZE;
        transfer(&bus, 0x29, 0x66, 2, false, legacy);
        next_error = HAL_I3C_ERROR_DATA_NACK;
        transfer(&bus, 0x29, 0x64, 2, false, legacy);
    } else if (!strcmp(argv[1], "rx_first")) {
        next_rc = HAL_OK;
        next_error = 0;
        transfer(&bus, 0x29, 0x66, 2, false, legacy);
        next_rc = HAL_ERROR;
        next_error = HAL_I3C_ERROR_ADDRESS_NACK;
        transfer(&bus, 0x29, 0, 1, true, legacy);
    } else if (!strcmp(argv[1], "failed_desc")) {
        next_add_rc = HAL_BUSY;
        transfer(&bus, 0x29, 0x66, 2, false, legacy);
    } else if (!strcmp(argv[1], "unexpected_ack")) {
        next_rc = HAL_OK;
        next_error = 0;
        transfer(&bus, 0x2b, 0, 0, false, legacy);
    } else if (!strcmp(argv[1], "independent_controllers")) {
        I3C_HandleTypeDef other = {.Instance = I3C2, .State = HAL_I3C_STATE_READY};
        other.Instance->TIMINGR0 = 0x22;
        transfer(&other, 0x29, 0, 0, false, legacy);
        next_rc = HAL_OK;
        next_error = 0;
        transfer(&bus, 0x29, 0x66, 2, false, legacy);
        transfer(&other, 0x29, 0x8c, 2, false, legacy);
        next_rc = HAL_ERROR;
        next_error = HAL_I3C_ERROR_ADDRESS_NACK;
        transfer(&bus, 0x29, 0, 1, true, legacy);
        next_error = HAL_I3C_ERROR_DATA_NACK;
        transfer(&other, 0x29, 0, 1, true, legacy);
    } else {
        assert(!strcmp(argv[1], "other_modes"));
        transfer(&bus, 0x29, 0x66, 2, false, I3C_PRIVATE_WITHOUT_ARB_STOP);
        I3C_TypeDef other = {0};
        bus.Instance = &other;
        transfer(&bus, 0x29, 0x66, 2, false, legacy);
    }
    d1_bus_trace_dump();
    return 0;
}
