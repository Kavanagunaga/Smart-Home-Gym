#include "stm32n6xx_hal.h"
#include "vl53l9_interface.h"
#include "vl53l9_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

I3C_TypeDef test_i3c_instances[2];
static DMA_Channel_TypeDef channels[2][4];
static DMA_HandleTypeDef dma[2][4];
static I3C_HandleTypeDef handles[2];
static vl53l9_device_t devices[2];
_Alignas(32) static uint8_t output[2][64];
int platform_i3c_dma_rx_prepare(void *const, uint8_t *, uint32_t);
int platform_i3c_dma_rx_finish(void *const, bool);
#ifdef CACHE_API_STUBS_FOR_BASELINE
/* Model Stage 2's application post-invalidate, without adding its missing RX preparation. */
static uint8_t *baseline_buffer;
static uint32_t baseline_capacity;
int platform_i3c_dma_rx_prepare(void *const d, uint8_t *b, uint32_t n) {
    (void)d; baseline_buffer = b; baseline_capacity = n; return 0;
}
int platform_i3c_dma_rx_finish(void *const d, bool completed) {
    (void)d;
    if (completed) SCB_InvalidateDCache_by_Addr(baseline_buffer, (int32_t)baseline_capacity);
    return 0;
}
#endif
static uint32_t primask;
static unsigned add_calls, receive_calls, tx_calls;
static unsigned clean_calls;
static uint32_t *clean_address;
static int32_t clean_size;
static unsigned prepare_calls, invalidate_calls;
static bool pending[2];
static uint32_t visible_control;
#define RAW_CAPACITY 14848u
#define DMA_BYTES 13608u
_Alignas(32) static uint8_t guarded_raw[2][RAW_CAPACITY + 64];
static uint8_t backing_ram[2][RAW_CAPACITY];
static bool dirty[2][RAW_CAPACITY / 32];
static bool cache_model;
static int fail_add_call, fail_poll_tx, fail_dma_partial;
static int reenter_on_tx, reenter_result;
static unsigned reenter_add_calls;
static const uint32_t read_control = 0xc0130040u;

uint32_t __get_PRIMASK(void) { return primask; }
void __disable_irq(void) { primask = 1; }
void __set_PRIMASK(uint32_t value) { primask = value; }
HAL_I3C_StateTypeDef HAL_I3C_GetState(const I3C_HandleTypeDef *h) { return h->State; }
HAL_DMA_StateTypeDef HAL_DMA_GetState(const DMA_HandleTypeDef *h) { return h->State; }
void HAL_Delay(uint32_t ms) { (void)ms; }
void SCB_CleanDCache_by_Addr(uint32_t *p, int32_t size) {
    ++clean_calls;
    clean_address = p;
    clean_size = size;
    visible_control = *p;
}

static void maintain_raw(volatile void *p, int32_t size, bool clean) {
    CHECK(((uintptr_t)p & 31u) == 0 && size > 0 && (size & 31) == 0);
    if (!cache_model) return;
    unsigned region;
    for (region = 0; region != 2; ++region)
        if (p == &guarded_raw[region][32]) break;
    CHECK(region < 2 && size == RAW_CAPACITY);
    uint8_t *cpu = &guarded_raw[region][32];
    for (unsigned line = 0; line != RAW_CAPACITY / 32; ++line) {
        if (clean && dirty[region][line])
            memcpy(&backing_ram[region][line * 32], &cpu[line * 32], 32);
        memcpy(&cpu[line * 32], &backing_ram[region][line * 32], 32);
        dirty[region][line] = false;
    }
}

void SCB_CleanInvalidateDCache_by_Addr(volatile void *p, int32_t size) {
    ++prepare_calls;
    maintain_raw(p, size, true);
}

void SCB_InvalidateDCache_by_Addr(volatile void *p, int32_t size) {
    ++invalidate_calls;
    maintain_raw(p, size, false);
}

HAL_StatusTypeDef HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *h, const void *ccc,
        const I3C_PrivateTypeDef *d, I3C_XferTypeDef *ctx, uint8_t count, uint32_t option) {
    (void)ccc;
    (void)option;
    ++add_calls;
    /* Match installed HAL: these assignments precede its busy-state validation. */
    h->ErrorCode = 0;
    h->pPrivateDesc = d;
    h->pXferData = ctx;
    if (h->State != HAL_I3C_STATE_READY && h->State != HAL_I3C_STATE_LISTEN)
        return HAL_BUSY;
    if (fail_add_call && add_calls == (unsigned)fail_add_call)
        return HAL_ERROR;
    CHECK(count == 1);
    CHECK(ctx->CtrlBuf.Size == 1);
    CHECK(d->TargetAddr == 0x29);
    ctx->CtrlBuf.pBuffer[0] = d->Direction == HAL_I3C_DIRECTION_READ ? read_control : 0xc0020002u;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *h, I3C_XferTypeDef *ctx, uint32_t timeout) {
    ++tx_calls;
    CHECK(timeout == 100);
    CHECK(ctx->TxBuf.pBuffer != NULL);
    CHECK(ctx->TxBuf.Size >= 2);
    CHECK(h->pPrivateDesc->TxBuf.pBuffer == ctx->TxBuf.pBuffer);
    if (reenter_on_tx) {
        reenter_on_tx = 0;
        unsigned before = add_calls;
        reenter_result = vl53l9_read_async(&devices[0], 0x4567, output[1], sizeof output[1]);
        reenter_add_calls = add_calls - before;
    }
    return fail_poll_tx ? HAL_ERROR : HAL_OK;
}

HAL_StatusTypeDef HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *h, I3C_XferTypeDef *ctx, uint32_t timeout) {
    (void)h;
    CHECK(timeout == 100);
    memset(ctx->RxBuf.pBuffer, 0x5a, ctx->RxBuf.Size);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I3C_Ctrl_Receive_DMA(I3C_HandleTypeDef *h, I3C_XferTypeDef *ctx) {
    ++receive_calls;
    h->pXferData = ctx;
    h->State = HAL_I3C_STATE_BUSY_RX;
    h->hdmacr->State = HAL_DMA_STATE_BUSY;
    h->hdmacr->Instance->CCR = DMA_CCR_EN;
    h->hdmacr->ErrorCode = HAL_DMA_ERROR_NONE;
    h->hdmarx->State = HAL_DMA_STATE_BUSY;
    h->hdmarx->Instance->CCR = DMA_CCR_EN;
    h->hdmarx->ErrorCode = HAL_DMA_ERROR_NONE;
    h->Instance->CFGR = I3C_CFGR_CDMAEN | I3C_CFGR_RXDMAEN;
    pending[h == &handles[1]] = true;
    CHECK(visible_control == read_control);
    if (cache_model) {
        CHECK(ctx->RxBuf.pBuffer == &guarded_raw[0][32] && ctx->RxBuf.Size == DMA_BYTES);
        memset(backing_ram[0], 0x6d, DMA_BYTES);
        /* An eviction while DMA runs must not write dirty old CPU data over new RAM. */
        for (unsigned line = 0; line != RAW_CAPACITY / 32; ++line)
            if (dirty[0][line])
                memcpy(&backing_ram[0][line * 32], &guarded_raw[0][32 + line * 32], 32);
    }
    if (fail_dma_partial) {
        /* HAL startup failure can restore I3C state before unsuccessful DMA cleanup. */
        h->State = HAL_I3C_STATE_READY;
        return HAL_ERROR;
    }
    return HAL_OK;
}

static void setup(void) {
    for (unsigned i = 0; i != 2; ++i) {
        for (unsigned j = 0; j != 4; ++j) {
            dma[i][j].Instance = &channels[i][j];
            dma[i][j].State = HAL_DMA_STATE_READY;
        }
        handles[i] = (I3C_HandleTypeDef){
            .Instance = &test_i3c_instances[i], .hdmacr = &dma[i][0],
            .hdmatx = &dma[i][1], .hdmarx = &dma[i][2], .hdmasr = &dma[i][3],
            .State = HAL_I3C_STATE_READY,
        };
        devices[i] = (vl53l9_device_t){
            .bus = &handles[i], .bus_type = PLATFORM_BUS_I3C, .address = 0x29,
        };
    }
}

static void stop_hardware(unsigned i) {
    for (unsigned j = 0; j != 4; ++j) {
        dma[i][j].Instance->CCR = 0;
        dma[i][j].State = HAL_DMA_STATE_READY;
    }
    handles[i].Instance->CFGR = 0;
    handles[i].State = HAL_I3C_STATE_READY;
}

static void complete(unsigned i) {
    stop_hardware(i);
    if (pending[i]) {
        CHECK(platform_i3c_dma_rx_finish(&devices[i], !fail_dma_partial) ==
              (fail_dma_partial ? VL53L9_ERROR_INVALID_OPERATION : 0));
        pending[i] = false;
    }
}

static int start(unsigned i) {
    int ret = platform_i3c_dma_rx_prepare(&devices[i], output[i], sizeof output[i]);
    if (ret) return ret;
    return vl53l9_read_async(&devices[i], 0x1234, output[i], sizeof output[i]);
}

__attribute__((noinline)) static void clobber_stack(void) {
    volatile unsigned char bytes[8192];
    for (size_t i = 0; i != sizeof bytes; ++i)
        bytes[i] = (unsigned char)i;
}

static void check_owned_transfer(unsigned i, I3C_XferTypeDef *ctx,
                                 const I3C_PrivateTypeDef *desc, uint32_t *control) {
    CHECK(handles[i].pXferData == ctx);
    CHECK(handles[i].pPrivateDesc == desc);
    CHECK(ctx->CtrlBuf.pBuffer == control);
    CHECK(*control == read_control);
    CHECK(ctx->RxBuf.pBuffer == output[i]);
    CHECK(ctx->RxBuf.Size == sizeof output[i]);
    CHECK(desc->Direction == HAL_I3C_DIRECTION_READ);
    CHECK(desc->RxBuf.pBuffer == output[i]);
    CHECK(desc->TargetAddr == 0x29);
}

static void test_lifetime(void) {
    CHECK(start(0) == 0);
    I3C_XferTypeDef *ctx = handles[0].pXferData;
    const I3C_PrivateTypeDef *desc = handles[0].pPrivateDesc;
    uint32_t *control = ctx->CtrlBuf.pBuffer;
    clobber_stack();
    check_owned_transfer(0, ctx, desc, control);
    CHECK(((uintptr_t)control & 31u) == 0);
    CHECK(clean_calls == 1);
    CHECK(clean_address == control && clean_size == 32);
    CHECK(primask == 0);
}

static void test_overlap(void) {
    CHECK(start(0) == 0);
    I3C_XferTypeDef *ctx = handles[0].pXferData;
    const I3C_PrivateTypeDef *desc = handles[0].pPrivateDesc;
    uint32_t *control = ctx->CtrlBuf.pBuffer;
    handles[0].ErrorCode = 0x1234;
    unsigned before = add_calls;
    CHECK(vl53l9_read_async(&devices[0], 0x5678, output[1], sizeof output[1]) < 0);
    CHECK(add_calls == before);
    CHECK(handles[0].ErrorCode == 0x1234);
    check_owned_transfer(0, ctx, desc, control);
}

static void test_sync_overlap(void) {
    CHECK(start(0) == 0);
    I3C_XferTypeDef *ctx = handles[0].pXferData;
    const I3C_PrivateTypeDef *desc = handles[0].pPrivateDesc;
    unsigned before = add_calls;
    uint8_t b = 1;
    uint16_t w = 1;
    uint32_t d = 1;
    CHECK(vl53l9_read(&devices[0], 1, &b, 1) < 0);
    CHECK(vl53l9_read8(&devices[0], 1, &b) < 0);
    CHECK(vl53l9_read16(&devices[0], 1, &w) < 0);
    CHECK(vl53l9_read32(&devices[0], 1, &d) < 0);
    CHECK(vl53l9_write(&devices[0], 1, &b, 1) < 0);
    CHECK(vl53l9_write8(&devices[0], 1, b) < 0);
    CHECK(vl53l9_write16(&devices[0], 1, w) < 0);
    CHECK(vl53l9_write32(&devices[0], 1, d) < 0);
    CHECK(add_calls == before);
    CHECK(handles[0].pXferData == ctx && handles[0].pPrivateDesc == desc);
}

static void test_reentry(void) {
    reenter_on_tx = 1;
    CHECK(start(0) == 0);
    CHECK(reenter_result < 0);
    CHECK(reenter_add_calls == 0);
    CHECK(receive_calls == 1);
    CHECK(primask == 0);
}

static void test_dma_busy(void) {
    CHECK(start(0) == 0);
    handles[0].State = HAL_I3C_STATE_READY;
    unsigned before = add_calls;
    CHECK(start(0) < 0);
    CHECK(add_calls == before);
}

static void test_abort_pending(void) {
    CHECK(start(0) == 0);
    handles[0].State = HAL_I3C_STATE_READY;
    handles[0].Instance->CFGR = 0;
    for (unsigned j = 0; j != 4; ++j) {
        dma[0][j].Instance->CCR = 0;
        dma[0][j].State = HAL_DMA_STATE_READY;
    }
    dma[0][2].State = HAL_DMA_STATE_ABORT;
    unsigned before = add_calls;
    CHECK(start(0) < 0);
    CHECK(add_calls == before);
    complete(0);
    CHECK(start(0) == 0);
}

static void test_dma_enabled(void) {
    CHECK(start(0) == 0);
    complete(0);
    dma[0][0].Instance->CCR = DMA_CCR_EN;
    unsigned before = add_calls;
    CHECK(start(0) < 0);
    CHECK(add_calls == before);
    complete(0);
    CHECK(start(0) == 0);
}

static void test_request_active(void) {
    CHECK(start(0) == 0);
    complete(0);
    handles[0].Instance->CFGR = I3C_CFGR_CDMAEN;
    unsigned before = add_calls;
    CHECK(start(0) < 0);
    CHECK(add_calls == before);
    complete(0);
    CHECK(start(0) == 0);
}

static void test_error_pending(void) {
    CHECK(start(0) == 0);
    complete(0);
    handles[0].State = HAL_I3C_STATE_ERROR;
    unsigned before = add_calls;
    CHECK(start(0) < 0 && add_calls == before);
    handles[0].State = HAL_I3C_STATE_READY;
    dma[0][0].State = HAL_DMA_STATE_ERROR;
    CHECK(start(0) < 0 && add_calls == before);
    complete(0);
    CHECK(start(0) == 0);
}

static void test_i3c_abort_pending(void) {
    CHECK(start(0) == 0);
    complete(0);
    handles[0].State = HAL_I3C_STATE_ABORT;
    unsigned before = add_calls;
    CHECK(start(0) < 0 && add_calls == before);
    complete(0);
    CHECK(start(0) == 0);
}

static void test_reuse(void) {
    CHECK(start(0) == 0);
    complete(0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[1], sizeof output[1]) == 0);
    CHECK(vl53l9_read_async(&devices[0], 0xabcd, output[1], sizeof output[1]) == 0);
    CHECK(handles[0].pXferData->RxBuf.pBuffer == output[1]);
    complete(0);
    uint8_t value = 0;
    CHECK(vl53l9_read8(&devices[0], 1, &value) == 0 && value == 0x5a);
    CHECK(vl53l9_write8(&devices[0], 1, 0xa5) == 0);
}

static void test_partial_start(void) {
    fail_dma_partial = 1;
    CHECK(start(0) < 0);
    I3C_XferTypeDef *ctx = handles[0].pXferData;
    const I3C_PrivateTypeDef *desc = handles[0].pPrivateDesc;
    uint32_t *control = ctx->CtrlBuf.pBuffer;
    clobber_stack();
    check_owned_transfer(0, ctx, desc, control);
    unsigned before = add_calls;
    CHECK(start(0) < 0 && add_calls == before);
    complete(0);
    fail_dma_partial = 0;
    CHECK(start(0) == 0);
}

static void test_early_failures(void) {
    fail_add_call = 1;
    CHECK(start(0) < 0);
    fail_add_call = 0;
    fail_poll_tx = 1;
    CHECK(start(0) < 0);
    fail_poll_tx = 0;
    CHECK(start(0) == 0);
}

static void test_sync_failures(void) {
    uint8_t value;
    fail_add_call = 1;
    CHECK(vl53l9_read8(&devices[0], 1, &value) < 0);
    fail_add_call = 0;
    CHECK(vl53l9_read8(&devices[0], 1, &value) == 0);
    fail_poll_tx = 1;
    CHECK(vl53l9_write8(&devices[0], 1, 1) < 0);
    fail_poll_tx = 0;
    CHECK(vl53l9_write8(&devices[0], 1, 1) == 0);
}

static void test_isolation(void) {
    CHECK(start(0) == 0);
    I3C_XferTypeDef *first = handles[0].pXferData;
    uint32_t *control = first->CtrlBuf.pBuffer;
    CHECK(start(1) == 0);
    CHECK(handles[1].pXferData != first);
    CHECK(first->RxBuf.pBuffer == output[0]);
    CHECK(*control == read_control);
    complete(0);
    CHECK(start(0) == 0);
    CHECK(handles[1].State == HAL_I3C_STATE_BUSY_RX);
}

static void test_invalid(void) {
    CHECK(vl53l9_read_async(NULL, 1, output[0], 1) < 0);
    CHECK(vl53l9_read_async(&devices[0], 1, NULL, 1) < 0);
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], 0) < 0);
    devices[0].bus_type = PLATFORM_BUS_I2C;
    CHECK(start(0) < 0);
    devices[0].bus_type = PLATFORM_BUS_I3C;
    devices[0].bus = NULL;
    CHECK(start(0) < 0);
    I3C_TypeDef unknown_instance = {0};
    devices[0].bus = &handles[0];
    handles[0].Instance = &unknown_instance;
    CHECK(start(0) < 0);
    CHECK(add_calls == 0);
}

static void test_primask(void) {
    primask = 1;
    CHECK(start(0) == 0);
    CHECK(primask == 1);
    CHECK(start(0) < 0);
    CHECK(primask == 1);
}

static void test_cache_prepare(void) {
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], sizeof output[0]) == 0);
    CHECK(prepare_calls == 1 && invalidate_calls == 0 && add_calls == 0);
    uint8_t value;
    CHECK(vl53l9_read8(&devices[0], 1, &value) == 0); /* Sensor register checks still precede DMA. */
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], sizeof output[0]) == 0);
}

static void test_cache_bounds(void) {
    unsigned before = prepare_calls;
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], NULL, 64) < 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0] + 1, 32) < 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], 0) < 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], 63) < 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], 0x80000000u) < 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], (uint8_t *)(UINTPTR_MAX - 31U), 64) < 0);
    CHECK(prepare_calls == before && add_calls == 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], 64) == 0);
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], 65) < 0);
    CHECK(vl53l9_read_async(&devices[0], 1, output[1], 32) < 0);
    CHECK(add_calls == 0);
}

static void test_cache_finish(void) {
    CHECK(start(0) == 0);
    unsigned before = invalidate_calls;
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) < 0 && invalidate_calls == before);
    stop_hardware(0);
    uint8_t b;
    CHECK(vl53l9_read8(&devices[0], 1, &b) < 0); /* CPU ownership has not been reclaimed. */
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == 0);
    CHECK(invalidate_calls == before + 1);
    CHECK(vl53l9_read8(&devices[0], 1, &b) == 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) < 0);
}

static void test_cache_abort(void) {
    CHECK(start(0) == 0);
    handles[0].State = HAL_I3C_STATE_ABORT;
    CHECK(platform_i3c_dma_rx_finish(&devices[0], false) < 0 && invalidate_calls == 0);
    stop_hardware(0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], false) == VL53L9_ERROR_INVALID_OPERATION);
    CHECK(invalidate_calls == 1 && start(0) == 0);
}

static void test_cache_error(void) {
    CHECK(start(0) == 0);
    handles[0].ErrorCode = 0x40;
    stop_hardware(0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == VL53L9_ERROR_INVALID_OPERATION);
    CHECK(invalidate_calls == 1 && handles[0].ErrorCode == 0x40);
    CHECK(start(0) == 0);
}

static void test_cache_dma_error(void) {
    for (unsigned channel = 0; channel < 3; channel += 2) {
        CHECK(start(0) == 0);
        stop_hardware(0);
        dma[0][channel].ErrorCode = 0x20;
        CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == VL53L9_ERROR_INVALID_OPERATION);
        CHECK(dma[0][channel].ErrorCode == 0x20);
        dma[0][channel].ErrorCode = HAL_DMA_ERROR_NONE;
    }
    CHECK(invalidate_calls == 2);
}

static void test_cache_partial(void) {
    fail_dma_partial = 1;
    CHECK(start(0) < 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], false) < 0 && invalidate_calls == 0);
    stop_hardware(0);
    /* A partial/failed submission cannot be promoted to a valid frame by a caller. */
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == VL53L9_ERROR_INVALID_OPERATION);
    CHECK(invalidate_calls == 1);
    fail_dma_partial = 0;
    CHECK(start(0) == 0);
}

static void test_cache_unprepared(void) {
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], 32) < 0);
    CHECK(add_calls == 0 && prepare_calls == 0 && invalidate_calls == 0);
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], 64) == 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], true) < 0 && invalidate_calls == 0);
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], 32) == 0);
}

static void test_cache_cancel(void) {
    CHECK(platform_i3c_dma_rx_prepare(&devices[0], output[0], 64) == 0);
    fail_add_call = 1;
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], 32) < 0);
    CHECK(platform_i3c_dma_rx_finish(&devices[0], false) == VL53L9_ERROR_INVALID_OPERATION);
    CHECK(invalidate_calls == 0 && receive_calls == 0);
    fail_add_call = 0;
    CHECK(vl53l9_read_async(&devices[0], 1, output[0], 32) < 0);
    CHECK(start(0) == 0);
}

static void test_cache_model(void) {
    cache_model = true;
    for (unsigned r = 0; r != 2; ++r) {
        memset(guarded_raw[r], 0xcc, sizeof guarded_raw[r]);
        memset(&guarded_raw[r][32], 0xa3, RAW_CAPACITY);
        memset(backing_ram[r], 0x55, RAW_CAPACITY);
        for (unsigned i = 0; i != RAW_CAPACITY / 32; ++i) dirty[r][i] = true;
    }
    uint8_t *raw = &guarded_raw[0][32];
    for (unsigned cycle = 0; cycle != 2; ++cycle) {
        CHECK(platform_i3c_dma_rx_prepare(&devices[0], raw, RAW_CAPACITY) == 0);
        CHECK(vl53l9_read_async(&devices[0], 1, raw, DMA_BYTES) == 0);
        memset(&guarded_raw[1][32], 0xb7, 64); /* Processing the OTHER raw buffer during DMA. */
        stop_hardware(0);
        CHECK(platform_i3c_dma_rx_finish(&devices[0], true) == 0);
        for (unsigned i = 0; i != DMA_BYTES; ++i) CHECK(raw[i] == 0x6d);
        for (unsigned i = 0; i != 32; ++i) {
            CHECK(guarded_raw[0][i] == 0xcc && guarded_raw[0][RAW_CAPACITY + 32 + i] == 0xcc);
            CHECK(guarded_raw[1][32 + i] == 0xb7);
        }
        CHECK(dirty[1][0] && backing_ram[1][0] == 0x55);
        /* ACK appends DSS/status only AFTER CPU ownership is restored. */
        memset(raw + DMA_BYTES, 0x3c, RAW_CAPACITY - DMA_BYTES);
        for (unsigned i = DMA_BYTES / 32; i != RAW_CAPACITY / 32; ++i) dirty[0][i] = true;
    }
    CHECK(raw[DMA_BYTES] == 0x3c);
    CHECK(prepare_calls == 2 && invalidate_calls == 2);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    setup();
    struct { const char *name; void (*run)(void); } tests[] = {
        {"lifetime", test_lifetime}, {"overlap", test_overlap},
        {"sync_overlap", test_sync_overlap}, {"reentry", test_reentry},
        {"dma_busy", test_dma_busy}, {"abort_pending", test_abort_pending},
        {"dma_enabled", test_dma_enabled}, {"request_active", test_request_active},
        {"error_pending", test_error_pending}, {"i3c_abort_pending", test_i3c_abort_pending},
        {"reuse", test_reuse}, {"partial_start", test_partial_start},
        {"early_failures", test_early_failures}, {"sync_failures", test_sync_failures},
        {"isolation", test_isolation},
        {"invalid", test_invalid}, {"primask", test_primask},
        {"cache_prepare", test_cache_prepare}, {"cache_bounds", test_cache_bounds},
        {"cache_finish", test_cache_finish}, {"cache_abort", test_cache_abort},
        {"cache_error", test_cache_error}, {"cache_model", test_cache_model},
        {"cache_dma_error", test_cache_dma_error}, {"cache_partial", test_cache_partial},
        {"cache_unprepared", test_cache_unprepared},
        {"cache_cancel", test_cache_cancel},
    };
    for (size_t i = 0; i != sizeof tests / sizeof tests[0]; ++i) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].run();
            return 0;
        }
    }
    fprintf(stderr, "Unknown test: %s\n", argv[1]);
    return 2;
}
