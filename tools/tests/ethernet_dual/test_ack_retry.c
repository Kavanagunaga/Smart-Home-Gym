#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define I3C_SER_ANACK 0x100U
#define HAL_I3C_ERROR_ADDRESS_NACK I3C_SER_ANACK
#define HAL_I3C_ERROR_NONE 0U
#define VL53L9_ERROR_INVALID_OPERATION (-4)
#define I3C_CFGR_TXFLUSH 1U
#define I3C_CFGR_RXFLUSH 2U
#define I3C_CFGR_CFLUSH 4U
#define I3C_CFGR_SFLUSH 8U
#define SET_BIT(reg, bits) ((reg) |= (bits))

typedef struct { uint32_t SER, CFGR; bool error_event; } I3C_TypeDef;
typedef struct { I3C_TypeDef *Instance; uint32_t ErrorCode; } I3C_HandleTypeDef;
typedef struct { I3C_HandleTypeDef *bus; } vl53l9_device_t;
typedef uint8_t I3C_PrivateTypeDef, I3C_XferTypeDef, i3c_transfer_storage_t;

typedef struct {
    char op;
    int rc;
    uint32_t ser, error;
    bool event;
} outcome_t;

static I3C_TypeDef peripheral;
static I3C_HandleTypeDef bus = { .Instance = &peripheral };
static vl53l9_device_t device = { .bus = &bus };
static i3c_transfer_storage_t storage;
static bool available;
static const outcome_t *outcomes;
static size_t count, used;
static unsigned clears, delays;

static bool LL_I3C_IsActiveFlag_ERR(const I3C_TypeDef *instance)
{
    return instance->error_event;
}

static void LL_I3C_ClearFlag_ERR(I3C_TypeDef *instance)
{
    assert(instance == &peripheral);
    instance->error_event = false;
    ++clears;
}

static i3c_transfer_storage_t *_i3c_acquire(I3C_HandleTypeDef *handle, bool finish_rx)
{
    assert(handle == &bus && !finish_rx);
    return available ? &storage : NULL;
}

static void _i3c_release_call(i3c_transfer_storage_t *owned)
{
    assert(owned == &storage);
}

static void eth_dual_delay(uint32_t ms)
{
    assert(ms == 1U && !peripheral.error_event && bus.ErrorCode == 0U && peripheral.CFGR == 15U);
    ++delays;
}

static int transfer_once(void *sensor, char op)
{
    assert(sensor == &device && used < count && outcomes[used].op == op);
    const outcome_t *step = &outcomes[used++];
    peripheral.SER = step->ser;
    peripheral.error_event = step->event;
    bus.ErrorCode = step->error;
    return step->rc;
}

static int _i3c_read_once(void *sensor, I3C_PrivateTypeDef *desc, I3C_XferTypeDef *ctx)
{
    assert(desc == NULL && ctx == NULL);
    return transfer_once(sensor, 'r');
}

static int _i3c_write_once(void *sensor, I3C_PrivateTypeDef *desc, I3C_XferTypeDef *ctx)
{
    assert(desc == NULL && ctx == NULL);
    return transfer_once(sensor, 'w');
}

static int vl53l9_get_frame_async_ack(void *, uint8_t *, uint16_t);
#include "eth_dual_ack.inc"

/* Model a command write followed by its completion read. */
static int vl53l9_get_frame_async_ack(void *sensor, uint8_t *raw, uint16_t size)
{
    assert(raw == NULL && size == 0U);
    int rc = _i3c_write(sensor, NULL, NULL);
    return rc ? rc : _i3c_read(sensor, NULL, NULL);
}

static void setup(const outcome_t *steps, size_t len, bool idle)
{
    outcomes = steps;
    count = len;
    used = clears = delays = 0U;
    peripheral = (I3C_TypeDef){0};
    bus.ErrorCode = 0U;
    available = idle;
}

#define RUN(result, expected_retries, idle, ...) do { \
    const outcome_t steps[] = { __VA_ARGS__ }; \
    setup(steps, sizeof steps / sizeof steps[0], idle); \
    assert(eth_dual_ack_frame(1, &device, NULL, 0) == (result)); \
    assert(used == count && delays == (expected_retries) && clears == delays); \
} while (0)

int main(void)
{
    const uint32_t nack = I3C_SER_ANACK;
    const int fail = VL53L9_ERROR_INVALID_OPERATION;
    RUN(0, 0, true, {'w', 0, nack, 0, false}, {'r', 0, nack, 0, false});
    RUN(0, 1, true, {'w', 0, 0, 0, false}, {'r', fail, nack, nack, false}, {'r', 0, nack, 0, false});
    RUN(0, 1, true, {'w', 0, nack, 0, true}, {'w', 0, nack, 0, false}, {'r', 0, 0, 0, false});
    RUN(fail, 3, true, {'w', fail, 0, 0, false}, {'w', 0, 0, 0, false},
        {'r', fail, nack, nack, false}, {'r', fail, nack, nack, false}, {'r', fail, nack, nack, false});
    assert(bus.ErrorCode == nack);
    RUN(fail, 0, false, {'w', fail, nack, nack, false});
    assert(bus.ErrorCode == nack);

    const outcome_t outside[] = {{'r', fail, nack, nack, false}};
    setup(outside, sizeof outside / sizeof outside[0], true);
    assert(_i3c_read(&device, NULL, NULL) == fail);
    assert(used == 1U && clears == 0U && delays == 0U);
}
