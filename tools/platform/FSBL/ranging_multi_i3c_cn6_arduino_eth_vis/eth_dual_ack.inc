/* Included by the Ethernet platform overlay after the private I3C transport. */
#include <stdio.h>

#define MAX_ACK_RETRIES 3U

/* Frame ACK and the synchronous I3C accesses it issues run in the foreground. */
static struct {
    void *device;
    uint8_t id;
    unsigned retries;
} ack;

int eth_dual_ack_frame(uint8_t id, void *device, uint8_t *raw, uint16_t size)
{
    ack.device = device;
    ack.id = id;
    ack.retries = 0U;
    int rc = vl53l9_get_frame_async_ack(device, raw, size);
    ack.device = NULL;
    return rc;
}

typedef int (*i3c_transfer_t)(void *, I3C_PrivateTypeDef *, I3C_XferTypeDef *);

static int ack_transfer(i3c_transfer_t transfer, void *device,
                        I3C_PrivateTypeDef *descriptors, I3C_XferTypeDef *contexts)
{
    int rc = transfer(device, descriptors, contexts);
    if (ack.device == NULL || ack.device != device) {
        return rc;
    }

    I3C_HandleTypeDef *bus = ((vl53l9_device_t *)device)->bus;
    uint32_t failed_ser = 0U;
    bool retried = false;
    for (;;) {
        uint32_t ser = bus->Instance->SER;
        /* SER can retain an old NACK after the HAL consumed the error event. */
        bool nack = (bus->ErrorCode & HAL_I3C_ERROR_ADDRESS_NACK) != 0U ||
                    (LL_I3C_IsActiveFlag_ERR(bus->Instance) && (ser & I3C_SER_ANACK) != 0U);
        if (rc == 0 && !nack) {
            if (retried) {
                printf("[DUAL RETRY] id=%u stage=ack_sensor_frame attempt=%u SER=0x%08lX\n",
                       (unsigned)ack.id, ack.retries, (unsigned long)failed_ser);
            }
            return 0;
        }

        /* Reuse the transport's ownership check before touching the peripheral. */
        i3c_transfer_storage_t *storage = ack.retries < MAX_ACK_RETRIES ? _i3c_acquire(bus, false) : NULL;
        if (storage == NULL) {
            return rc != 0 ? rc : VL53L9_ERROR_INVALID_OPERATION;
        }
        LL_I3C_ClearFlag_ERR(bus->Instance);
        bus->ErrorCode = HAL_I3C_ERROR_NONE;
        /* Discard any bytes or control words left by the failed transfer. */
        SET_BIT(bus->Instance->CFGR, I3C_CFGR_TXFLUSH | I3C_CFGR_RXFLUSH |
                I3C_CFGR_CFLUSH | I3C_CFGR_SFLUSH);
        _i3c_release_call(storage);
        failed_ser = ser;
        retried = true;
        ++ack.retries;
        eth_dual_delay(1U);
        /* Retry this transfer so an ACK command that completed stays completed. */
        rc = transfer(device, descriptors, contexts);
    }
}

static int _i3c_read(void *const device, I3C_PrivateTypeDef *descriptors, I3C_XferTypeDef *contexts)
{
    return ack_transfer(_i3c_read_once, device, descriptors, contexts);
}

static int _i3c_write(void *const device, I3C_PrivateTypeDef *descriptors, I3C_XferTypeDef *contexts)
{
    return ack_transfer(_i3c_write_once, device, descriptors, contexts);
}
