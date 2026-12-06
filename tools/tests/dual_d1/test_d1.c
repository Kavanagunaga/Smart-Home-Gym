#include <assert.h>
#include <stdalign.h>
#include <stdio.h>
#include <string.h>

#include "d1.h"
#include "main.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"

typedef struct {
    bool high, initialized, calibrated;
    uint8_t legacy, deviceid, instance, dynamic;
} target_t;

static target_t targets[2];
static vl53l9_device_t descriptors[2];
static uint32_t ticks, primask, daa_calls, sets;
static unsigned health_samples[2];
static uint16_t initial_reads[7];
static unsigned initial_read_count, isolation_probes[2], post_move_probes, legacy_writes;
static unsigned daa_calls_by_bus[2], timing_calls_by_bus[2];
static bool identity_first, no_preprobes;
static uint32_t a_release_ms;
static int pending = -1;
static uint8_t reset_high_mask;
static const char *fault;
static void *dma_owner;
static uint8_t *rx;
static uint8_t *rx_by_device[2];

I3C_HandleTypeDef hi3c1, hi3c2;
static const uint32_t model_id = 0x53334C39U;

static I3C_HandleTypeDef *device_bus(const void *device) {
    return ((const vl53l9_device_t *)device)->bus;
}

static unsigned bus_index(const I3C_HandleTypeDef *bus) {
    assert(bus == &hi3c1 || bus == &hi3c2);
    return bus == &hi3c2;
}

static bool injecting(const char *name) {
    return strcmp(fault, name) == 0;
}

static bool health_fault_at(unsigned sample) {
    static const char *const faults[] = {
        "health_xshut", "health_volatile", "health_daa", "health_before_init",
        "health_init", "health_calibration", "health_dma", "health_standby",
    };
    return sample < sizeof faults / sizeof faults[0] && injecting(faults[sample]);
}

void HAL_Delay(uint32_t milliseconds) { ticks += milliseconds; }
uint32_t HAL_GetTick(void) { return ticks; }
void __disable_irq(void) { primask = 1; }
uint32_t __get_PRIMASK(void) { return primask; }
void __set_PRIMASK(uint32_t saved) { primask = saved; }

vl53l9_device_t *vl53l9_get_device(uint8_t id) {
    return id < 2 ? &descriptors[id] : NULL;
}

int d1_set_xshut(uint8_t id, bool high) {
    target_t *t = &targets[id];
    if (high && injecting("xshut_failed")) return VL53L9_ERROR_INVALID_STATE;
    t->high = high;
    if (!high) {
        *t = (target_t){.legacy = 0x29};
        reset_high_mask &= ~(1U << id);
    } else {
        assert(ticks >= 50U);
        assert(!dma_owner);
        if (id == D1_SENSOR_A) {
            assert(!reset_high_mask && ticks == 50U);
            a_release_ms = ticks;
        }
        if (id == D1_SENSOR_B && targets[0].high) {
            assert(targets[0].legacy == 0x2a);
            assert(targets[0].instance == 1);
        }
        reset_high_mask |= 1U << id;
    }
    return 0;
}

int d1_legacy_address_absent(uint8_t selected_id, uint8_t address) {
    I3C_HandleTypeDef *bus = device_bus(&descriptors[selected_id]);
    unsigned index = bus_index(bus);
    assert(address != 0x55);
    if (!reset_high_mask) {
        assert(isolation_probes[index] < 3 && address == 0x29U + isolation_probes[index]);
        ++isolation_probes[index];
    } else {
        assert(address == VL53L9_DEFAULT_7BIT_ADDRESS);
        ++post_move_probes;
    }
    bus->ErrorCode = 0;
    for (unsigned id = 0; id < 2; ++id) {
        if (device_bus(&descriptors[id]) == bus && targets[id].high && targets[id].legacy == address)
            return -3;
    }
    if (address == 0x29 && (injecting("occupied_default") ||
                           (index == 1 && injecting("i3c2_occupied_default")) ||
                           (reset_high_mask && injecting("default_still_present"))))
        return VL53L9_ERROR_INVALID_STATE;
    bus->ErrorCode = 0x100U; /* STM32N657 I3C_SER_ANACK, expected for absence. */
    return 0;
}

static target_t *addressed(void *device) {
    vl53l9_device_t *dev = device;
    const bool legacy = (dev->bus_property & PLATFORM_BUS_PROPERTY_I3C_LEGACY) != 0;
    target_t *match = NULL;
    for (unsigned id = 0; id < 2; ++id) {
        if (device_bus(&descriptors[id]) == dev->bus && targets[id].high &&
            dev->address == (legacy ? targets[id].legacy : targets[id].dynamic)) {
            assert(match == NULL); /* No transaction may address two responders. */
            match = &targets[id];
        }
    }
    return match;
}

static void record_initial_read(const target_t *target, uint16_t reg) {
    if ((identity_first || injecting("a_only")) && target == &targets[0] &&
        !target->dynamic && target->legacy == VL53L9_DEFAULT_7BIT_ADDRESS) {
        assert(reset_high_mask == D1_MASK_A);
        if (!initial_read_count) assert(ticks - a_release_ms == 50U);
        assert(initial_read_count < sizeof initial_reads / sizeof initial_reads[0]);
        initial_reads[initial_read_count++] = reg;
    }
}

int vl53l9_read8(void *dev, uint16_t reg, uint8_t *value) {
    I3C_HandleTypeDef *bus = device_bus(dev);
    bus->ErrorCode = 0;
    target_t *t = addressed(dev);
    if (!t) return -3;
    record_initial_read(t, reg);
    switch (reg) {
        case VL53L9_REGBASE_SOC_I3C_DEVICE_ID:
            if (injecting("config_read_failed")) {
                *value = 0xee; /* The first half succeeded and the second failed. */
                bus->ErrorCode = 0x100U;
                return VL53L9_ERROR_INVALID_OPERATION;
            }
            /* The bus responds at the hardware default before DEVICEID is applied. */
            *value = t->deviceid;
            if (t->legacy == VL53L9_DEFAULT_7BIT_ADDRESS && injecting("initial_wrong_deviceid"))
                *value = VL53L9_DEFAULT_7BIT_ADDRESS;
            if (t->legacy != VL53L9_DEFAULT_7BIT_ADDRESS && injecting("post_wrong_deviceid"))
                *value = 0;
            break;
        case VL53L9_REGBASE_SOC_I3C_INSTANCE_ID:
            *value = t->instance;
            if (t->legacy == VL53L9_DEFAULT_7BIT_ADDRESS && injecting("initial_wrong_instance"))
                *value = 1;
            if (t->legacy != VL53L9_DEFAULT_7BIT_ADDRESS && injecting("post_wrong_instance"))
                *value = 0;
            break;
        case VL53L9_REGBASE_SOC_I3C_ID_CHANGE_CTRL: *value = 0; break;
        case VL53L9_REGADDR_SYSTEM_FSM: *value = t->initialized || injecting("fsm_mismatch") ? 2 : 1; break;
        case VL53L9_REGADDR_COMMAND_ERROR:
        case VL53L9_REGADDR_FRAME_READY:
            *value = 0;
            break;
        case VL53L9_REGADDR_ERROR_STATUS: {
            assert(!dma_owner);
            unsigned sample = health_samples[t - targets]++;
            ++ticks;
            *value = health_fault_at(sample) && !injecting("health_daa") ? 0x80 : 0;
            if (!sample && injecting("health_status_read_failed")) {
                *value = 0x80; /* Failed transfer data must never be latched. */
                bus->ErrorCode = 0x100;
                return VL53L9_ERROR_INVALID_OPERATION;
            }
            if (sample == 4 && injecting("health_code_read_failed")) *value = 0x80;
            break;
        }
        case VL53L9_REGADDR_COMMAND: *value = 0; break;
        default: assert(0);
    }
    return 0;
}

int vl53l9_write8(void *dev, uint16_t reg, uint8_t value) {
    target_t *t = addressed(dev);
    assert(t && !t->dynamic && !dma_owner);
    ++legacy_writes;
    if (injecting("program_failed")) return VL53L9_ERROR_INVALID_OPERATION;
    unsigned id = (unsigned)(t - targets);
    switch (reg) {
        case VL53L9_REGBASE_SOC_I3C_INSTANCE_ID: t->instance = value; break;
        case VL53L9_REGBASE_SOC_I3C_DEVICE_ID: t->deviceid = value; break;
        case VL53L9_REGBASE_SOC_I3C_ID_CHANGE_CTRL:
            assert(value == 1 && t->instance == id + 1 && t->deviceid == 0x2a + id);
            if (!injecting("move_failed")) t->legacy = t->deviceid;
            break;
        default: assert(0);
    }
    return 0;
}

int vl53l9_read32(void *dev, uint16_t reg, uint32_t *value) {
    device_bus(dev)->ErrorCode = 0;
    target_t *t = addressed(dev);
    if (!t) return -3;
    record_initial_read(t, reg);
    if (reg == VL53L9_REGADDR_MODEL_ID) {
        *value = model_id ^ injecting("model_mismatch");
        return 0;
    }
    assert(reg == VL53L9_REGADDR_FRAME_COUNTER);
    *value = 0;
    return 0;
}

int vl53l9_init(void *dev) {
    target_t *t = addressed(dev);
    assert(t && t->dynamic && !dma_owner);
    if (t == &targets[1] && injecting("init_b_failed")) return -3;
    t->initialized = true;
    return 0;
}

int vl53l9_get_calib_data(void *dev, uint8_t *buffer) {
    target_t *t = addressed(dev);
    assert(t && t->initialized && !dma_owner);
    memset(buffer, 0x34 + (int)(t - targets), VL53L9_CALIB_DATA_SIZE);
    t->calibrated = true;
    return 0;
}

int vl53l9_read16(void *dev, uint16_t reg, uint16_t *value) {
    target_t *t = addressed(dev);
    assert(t && !dma_owner && reg == VL53L9_REGADDR_ERROR_CODE && health_samples[t - targets]);
    record_initial_read(t, reg);
    unsigned sample = health_samples[t - targets] - 1;
    ++ticks;
    I3C_HandleTypeDef *bus = device_bus(dev);
    bus->ErrorCode = 0;
    *value = health_fault_at(sample) && !injecting("health_calibration") ? 5 : 0;
    if (!sample && injecting("health_status_read_failed")) *value = 5;
    if (!sample && injecting("health_code_nonzero")) *value = 5;
    if (bus == &hi3c2 && injecting("i3c2_health_fault")) *value = 5;
    if (sample == 4 && injecting("health_code_read_failed")) {
        *value = 5;
        bus->ErrorCode = 0x100;
        return VL53L9_ERROR_INVALID_OPERATION;
    }
    return 0;
}

int d1_set_sdr_timing(uint8_t id) {
    assert(pending < 0 && sets != 0);
    assert(targets[id].dynamic == 0x2aU + id);
    unsigned bus = bus_index(device_bus(&descriptors[id]));
    assert(daa_calls_by_bus[bus] >= 2 && timing_calls_by_bus[bus] == 0);
    ++timing_calls_by_bus[bus];
    return 0;
}

HAL_StatusTypeDef HAL_I3C_Ctrl_DynAddrAssign(I3C_HandleTypeDef *h, uint64_t *payload,
                                           uint32_t option, uint32_t timeout) {
    unsigned bus = bus_index(h);
    assert(!dma_owner && timeout != 0);
    assert(option == (daa_calls_by_bus[bus] == 0 ? I3C_RSTDAA_THEN_ENTDAA : I3C_ONLY_ENTDAA));
    ++daa_calls_by_bus[bus];
    ++daa_calls;
    if (injecting("daa_missing")) return HAL_OK;
    if (injecting("daa_bus_error")) return HAL_ERROR;
    if (bus == 1 && injecting("i3c2_daa_bus_error")) {
        h->ErrorCode = 0x200;
        return HAL_ERROR;
    }
    /* Return B first so arbitration order cannot stand in for device identity. */
    for (int id = 1; id >= 0; --id) {
        if (device_bus(&descriptors[id]) == h && targets[id].high && !targets[id].dynamic) {
            pending = id;
            uint8_t instance = targets[id].instance;
            if (injecting("daa_duplicate") && sets) instance = 2;
            if (injecting("daa_unexpected")) instance = 3;
            if (bus == 1 && injecting("i3c2_wrong_pid")) instance = 1;
            uint64_t pid = 0x020812340012ULL | ((uint64_t)instance << 12);
            *payload = __builtin_bswap64(pid << 16);
            return HAL_BUSY;
        }
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I3C_Get_ENTDAA_Payload_Info(I3C_HandleTypeDef *h, uint64_t payload,
                                               I3C_ENTDAAPayloadTypeDef *info) {
    assert(pending >= 0 && h == device_bus(&descriptors[pending]));
    uint64_t pid = __builtin_bswap64(payload) >> 16;
    info->PID.MIPIID = (pid >> 12) & 0xf;
    info->PID.MIPIMID = pid >> 33;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I3C_Ctrl_SetDynAddr(I3C_HandleTypeDef *h, uint8_t address) {
    assert(pending >= 0 && h == device_bus(&descriptors[pending]) && address == 0x2a + pending);
    if (injecting("daa_address_error")) return HAL_ERROR;
    targets[pending].dynamic = address;
    pending = -1;
    ++sets;
    return HAL_OK;
}

int platform_i3c_dma_rx_prepare(void *dev, uint8_t *buffer, uint32_t capacity) {
    assert(addressed(dev) && !dma_owner && capacity == 32 && (uintptr_t)buffer % 32 == 0);
    unsigned id = (unsigned)((vl53l9_device_t *)dev - descriptors);
    assert(!rx_by_device[1U - id] || rx_by_device[1U - id] != buffer);
    rx_by_device[id] = buffer;
    dma_owner = dev;
    rx = buffer;
    return 0;
}

int vl53l9_read_async(void *dev, uint16_t reg, volatile uint8_t *buffer, uint32_t size) {
    assert(dev == dma_owner && reg == VL53L9_REGADDR_MODEL_ID && buffer == rx && size == 4);
    return injecting("dma_start_error") ? -3 : 0;
}

int platform_acknowledge_event(uint8_t id, platform_event_t event) {
    assert(id < 2 && event == PLATFORM_I3C_DMA_RX_EVT);
    return 0;
}

int platform_wait_for_event(uint8_t id, platform_event_t event, uint32_t timeout) {
    assert(&descriptors[id] == dma_owner && event == PLATFORM_I3C_DMA_RX_EVT && timeout == 1000);
    return injecting("dma_wait_timeout") || (id == D1_SENSOR_B && injecting("i3c2_dma_timeout")) ? -1 : 0;
}

int platform_i3c_dma_rx_finish(void *dev, bool complete) {
    assert(dev == dma_owner && complete);
    if (injecting("dma_finish_error")) return -3;
    uint32_t observed = model_id ^ injecting("dma_data_error");
    memcpy(rx, &observed, sizeof observed);
    dma_owner = NULL;
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2 || (argc == 3 && !strcmp(argv[2], "--dual-i3c")));
    bool dual_i3c = argc == 3;
    fault = argv[1];
    const char *no_probe_prefix = "no_preprobes_";
    const char *identity_prefix = "identity_first_";
    no_preprobes = strncmp(fault, no_probe_prefix, strlen(no_probe_prefix)) == 0;
    identity_first = no_preprobes || strncmp(fault, identity_prefix, strlen(identity_prefix)) == 0;
    if (identity_first) fault += strlen(no_preprobes ? no_probe_prefix : identity_prefix);
    hi3c1.State = 0x10U; /* HAL_I3C_STATE_READY. */
    hi3c2.State = hi3c1.State;
    descriptors[0] = (vl53l9_device_t){
        .bus = &hi3c1, .bus_type = PLATFORM_BUS_I3C, .intr.pin = 512 };
    descriptors[1] = descriptors[0];
    if (dual_i3c) descriptors[1].bus = &hi3c2;
    descriptors[1].intr.pin = 1;
    if (injecting("irq_isolation")) {
        d1_record_falling(512);
        d1_record_falling(2);
        assert(d1_sample_irq(0).generation == 1 && d1_sample_irq(1).generation == 0);
        ticks = 25;
        d1_record_falling(1);
        d1_record_falling(1);
        primask = 1;
        assert(d1_sample_irq(1).generation == 2 && d1_sample_irq(1).tick_ms == 25 && primask == 1);
        return 0;
    }
    bool health_test = strncmp(fault, "health_", 7) == 0;
    uint8_t mask = injecting("a_only") || health_test || (identity_first && !injecting("b_only")) ? D1_MASK_A
                  : injecting("b_only") ? D1_MASK_B : D1_MASK_BOTH;
    bool success = injecting("a_only") || (injecting("b_only") && !identity_first) || injecting("dual");
    d1_start_mode_t mode = no_preprobes ? D1_START_IDENTITY_NO_PREPROBES
                             : identity_first ? D1_START_IDENTITY_FIRST : D1_START_HEALTH_FIRST;
    int rc = d1_bring_up(mask, mode);
    if (identity_first || injecting("a_only")) {
        const uint16_t identity_order[] = {
            VL53L9_REGADDR_MODEL_ID, VL53L9_REGBASE_SOC_I3C_INSTANCE_ID,
            VL53L9_REGBASE_SOC_I3C_DEVICE_ID, VL53L9_REGADDR_SYSTEM_FSM,
            VL53L9_REGADDR_ERROR_STATUS, VL53L9_REGADDR_ERROR_CODE, VL53L9_REGBASE_SOC_I3C_ID_CHANGE_CTRL,
        };
        const uint16_t health_order[] = {
            VL53L9_REGADDR_ERROR_STATUS, VL53L9_REGADDR_ERROR_CODE, VL53L9_REGADDR_MODEL_ID,
            VL53L9_REGBASE_SOC_I3C_INSTANCE_ID, VL53L9_REGBASE_SOC_I3C_DEVICE_ID,
            VL53L9_REGADDR_SYSTEM_FSM, VL53L9_REGBASE_SOC_I3C_ID_CHANGE_CTRL,
        };
        bool moved = success || injecting("default_still_present");
        unsigned expected_count = moved ? 7 : injecting("model_mismatch") ? 3
                                      : injecting("fsm_mismatch") ? 4 : health_test ? 6 : 0;
        assert(initial_read_count == expected_count);
        assert(memcmp(initial_reads, identity_first ? identity_order : health_order,
                      expected_count * sizeof initial_reads[0]) == 0);
        assert(isolation_probes[0] == (no_preprobes || injecting("b_only") ? 0U
                                     : injecting("occupied_default") ? 1U : 3U));
        assert(post_move_probes == (moved ? 1U : 0U));
        if (success) assert(health_samples[0] == 8 && health_samples[1] == 0);
        else {
            assert(legacy_writes == (moved ? 3U : 0U));
            assert(!daa_calls && !dma_owner);
        }
    }
    assert((rc == 0) == success);
    if (success) {
        assert(reset_high_mask == mask && !dma_owner && sets == (mask == D1_MASK_BOTH ? 2U : 1U));
        for (unsigned id = 0; id < 2; ++id) {
            if (mask & (1U << id)) assert(targets[id].calibrated && targets[id].dynamic == 0x2a + id);
        }
        if (dual_i3c) {
            for (unsigned id = 0; id < 2; ++id) {
                bool selected = (mask & (1U << id)) != 0U;
                assert(isolation_probes[id] == (selected ? 3U : 0U));
                assert(daa_calls_by_bus[id] == (selected ? 2U : 0U));
                assert(timing_calls_by_bus[id] == (unsigned)selected);
                assert(health_samples[id] == (selected ? 8U : 0U));
                assert((rx_by_device[id] != NULL) == selected);
            }
        }
        assert(d1_bring_up(mask, mode) != 0 && reset_high_mask == mask); /* One command per boot. */
    } else {
        assert(!reset_high_mask);
        if (injecting("i3c2_wrong_pid") || injecting("i3c2_daa_bus_error")) {
            assert(sets == 1 && daa_calls_by_bus[1] == 1 && !timing_calls_by_bus[1] && !dma_owner);
        }
        if (injecting("i3c2_occupied_default")) assert(!legacy_writes && !daa_calls && !dma_owner);
        if (injecting("i3c2_health_fault")) assert(legacy_writes == 3 && !daa_calls && !dma_owner);
        if (injecting("i3c2_dma_timeout")) assert(dma_owner == &descriptors[1] && rx_by_device[0] && rx_by_device[1]);
        if (injecting("dma_wait_timeout") || injecting("dma_start_error") || injecting("dma_finish_error"))
            assert(dma_owner == &descriptors[0] && !rx_by_device[1]); /* Quarantined. */
        if (injecting("move_failed") || injecting("occupied_default")) assert(!daa_calls);
        if (injecting("initial_wrong_deviceid") || injecting("initial_wrong_instance") ||
            injecting("post_wrong_deviceid") || injecting("post_wrong_instance")) {
            assert(rc == VL53L9_ERROR_INVALID_STATE && !daa_calls);
        }
        if (health_test) {
            assert(health_samples[1] == 0);
            if (health_samples[0] <= 2) assert(!daa_calls);
            if (health_samples[0] < 7) assert(!rx_by_device[0]);
        }
    }
    return 0;
}
