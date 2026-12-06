#include "d1_bus_trace.h"
#include "main.h"

#include <stdbool.h>
#include <stdio.h>

/* D1 polling only. No register accesses that consume FIFO entries, no IRQ writes,
 * and no UART output until the foreground owner has completed bring-up. */
typedef struct {
    uint32_t ms, state, error, ser, evr, ier, cfgr, timing0, timing1;
    uint32_t tx_left, rx_left;
} bus_sample_t;

typedef struct {
    uint32_t length, direction, control;
    uint16_t reg;
    uint8_t addr;
    bool reg_valid;
} descriptor_t;

typedef struct {
    descriptor_t desc;
    bus_sample_t pre, post;
    const char *phase;
    HAL_StatusTypeDef rc;
} record_t;

typedef struct {
    /* Three isolation probes and up to two post-move default-address checks. */
    record_t expected_probes[5], first_failure;
    unsigned probe_count;
    descriptor_t prepared, last_index;
    uintptr_t prepared_xfer;
} controller_trace_t;

#ifdef D1_DUAL_I3C
static controller_trace_t controllers[2];
#else
static controller_trace_t controllers[1];
#endif
static uint32_t start_ms;
static bool enabled;

static controller_trace_t *trace_for(const I3C_HandleTypeDef *bus) {
    if (!enabled || bus == NULL) return NULL;
    if (bus->Instance == I3C1) return &controllers[0];
#ifdef D1_DUAL_I3C
    if (bus->Instance == I3C2) return &controllers[1];
#endif
    return NULL;
}

void d1_bus_trace_begin(void) {
    start_ms = HAL_GetTick();
    enabled = true;
}

static bus_sample_t sample(const I3C_HandleTypeDef *bus) {
    return (bus_sample_t){
        .ms = HAL_GetTick() - start_ms, .state = bus->State, .error = bus->ErrorCode,
        .ser = bus->Instance->SER, .evr = bus->Instance->EVR, .ier = bus->Instance->IER,
        .cfgr = bus->Instance->CFGR,
        .timing0 = bus->Instance->TIMINGR0, .timing1 = bus->Instance->TIMINGR1,
        .tx_left = bus->TxXferCount, .rx_left = bus->RxXferCount,
    };
}

static void record(controller_trace_t *trace, const I3C_HandleTypeDef *bus, record_t *entry) {
    entry->post = sample(bus);
    bool probe = entry->desc.direction == HAL_I3C_DIRECTION_WRITE && entry->desc.length == 0U;
    if (probe && entry->rc == HAL_ERROR && entry->post.error == HAL_I3C_ERROR_ADDRESS_NACK &&
        entry->post.state == HAL_I3C_STATE_READY) {
        if (trace->probe_count < sizeof trace->expected_probes / sizeof trace->expected_probes[0]) {
            trace->expected_probes[trace->probe_count++] = *entry;
        }
    } else if ((probe || entry->rc != HAL_OK) && trace->first_failure.phase == NULL) {
        trace->first_failure = *entry;
    }
}

HAL_StatusTypeDef __real_HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *, const I3C_CCCTypeDef *,
    const I3C_PrivateTypeDef *, I3C_XferTypeDef *, uint8_t, uint32_t);
HAL_StatusTypeDef __real_HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);
HAL_StatusTypeDef __real_HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);

HAL_StatusTypeDef __wrap_HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *bus, const I3C_CCCTypeDef *ccc,
    const I3C_PrivateTypeDef *desc, I3C_XferTypeDef *xfer, uint8_t count, uint32_t option) {
    controller_trace_t *trace = trace_for(bus);
    if (trace == NULL) {
        return __real_HAL_I3C_AddDescToFrame(bus, ccc, desc, xfer, count, option);
    }

    trace->prepared_xfer = 0;
    descriptor_t index = trace->last_index;
    trace->last_index.reg_valid = false;
    if (count != 1U || option != I2C_PRIVATE_WITHOUT_ARB_STOP || desc == NULL || xfer == NULL) {
        return __real_HAL_I3C_AddDescToFrame(bus, ccc, desc, xfer, count, option);
    }

    descriptor_t current = {.addr = desc->TargetAddr, .direction = desc->Direction};
    if (desc->Direction == HAL_I3C_DIRECTION_READ) {
        current.length = desc->RxBuf.Size;
        if (index.reg_valid && index.addr == current.addr) {
            current.reg = index.reg;
            current.reg_valid = true;
        }
    } else {
        current.length = desc->TxBuf.Size;
        if (current.length >= 2U && desc->TxBuf.pBuffer != NULL) {
            const uint8_t *bytes = desc->TxBuf.pBuffer;
            current.reg = (uint16_t)((uint16_t)bytes[0] << 8 | bytes[1]);
            current.reg_valid = true;
        }
    }
    bus_sample_t pre = sample(bus);
    HAL_StatusTypeDef rc = __real_HAL_I3C_AddDescToFrame(bus, ccc, desc, xfer, count, option);
    if (rc == HAL_OK) {
        current.control = xfer->CtrlBuf.pBuffer[0];
        trace->prepared = current;
        trace->prepared_xfer = (uintptr_t)xfer;
    } else {
        record_t entry = {.desc = current, .pre = pre, .phase = "add_desc", .rc = rc};
        entry.post = sample(bus);
        if (trace->first_failure.phase == NULL) trace->first_failure = entry;
    }
    return rc;
}

static HAL_StatusTypeDef poll(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer, uint32_t timeout, bool rx) {
    HAL_StatusTypeDef (*transfer)(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t) =
        rx ? __real_HAL_I3C_Ctrl_Receive : __real_HAL_I3C_Ctrl_Transmit;
    controller_trace_t *trace = trace_for(bus);
    if (trace == NULL || trace->prepared_xfer == 0U || trace->prepared_xfer != (uintptr_t)xfer) {
        return transfer(bus, xfer, timeout);
    }

    trace->prepared_xfer = 0;
    record_t entry = {
        .desc = trace->prepared, .pre = sample(bus),
        .phase = rx ? "data_rx" : trace->prepared.length == 0U ? "address_probe"
                              : trace->prepared.length == 2U ? "index_tx" : "register_tx",
    };
    entry.rc = transfer(bus, xfer, timeout);
    if (entry.rc != HAL_OK || (!rx && entry.desc.length == 0U)) record(trace, bus, &entry);
    if (entry.rc == HAL_OK && !rx && entry.desc.length == 2U) trace->last_index = entry.desc;
    return entry.rc;
}

HAL_StatusTypeDef __wrap_HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer, uint32_t timeout) {
    return poll(bus, xfer, timeout, false);
}

HAL_StatusTypeDef __wrap_HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer, uint32_t timeout) {
    return poll(bus, xfer, timeout, true);
}

static void print_sample(const char *point, const bus_sample_t *s) {
    printf("[D1 BUS %s] t_ms=%lu state=0x%02lx hal_error=0x%08lx ser=0x%08lx evr=0x%08lx ier=0x%08lx "
           "cfgr=0x%08lx timing0=0x%08lx timing1=0x%08lx tx_left=%lu rx_left=%lu\n",
           point, (unsigned long)s->ms, (unsigned long)s->state, (unsigned long)s->error,
           (unsigned long)s->ser, (unsigned long)s->evr, (unsigned long)s->ier, (unsigned long)s->cfgr,
           (unsigned long)s->timing0, (unsigned long)s->timing1,
           (unsigned long)s->tx_left, (unsigned long)s->rx_left);
}

static void print_record(const char *kind, unsigned bus, const record_t *entry) {
    printf("[D1 BUS %s] op=%s addr=0x%02x dir=%c len=%lu hal_rc=%d",
           kind, entry->phase, (unsigned)entry->desc.addr,
           entry->desc.direction == HAL_I3C_DIRECTION_READ ? 'R' : 'W',
           (unsigned long)entry->desc.length, (int)entry->rc);
    if (entry->desc.reg_valid) printf(" reg=0x%04x", (unsigned)entry->desc.reg);
    if (entry->desc.control != 0U) printf(" ctrl=0x%08lx", (unsigned long)entry->desc.control);
    printf(" bus=I3C%u\n", bus);
    print_sample("PRE", &entry->pre);
    print_sample("POST", &entry->post);
}

void d1_bus_trace_dump(void) {
    enabled = false;
    for (unsigned bus = 0; bus < sizeof controllers / sizeof controllers[0]; ++bus) {
        const controller_trace_t *trace = &controllers[bus];
        for (unsigned i = 0; i < trace->probe_count; ++i)
            print_record("EXPECTED_NACK", bus + 1U, &trace->expected_probes[i]);
        if (trace->first_failure.phase != NULL) print_record("FIRST", bus + 1U, &trace->first_failure);
    }
}
