#include "d1.h"

#include "main.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"

#include <stdio.h>
#include <string.h>

/* DEVICE_MODEL_ID from the VL53L9CX register map. Addresses below are 7-bit. */
#define D1_MODEL_ID 0x53334C39UL
/* SOC_I3C_DEVICEID[6:0] resets to zero while the hardware address is 0x29. */
#define D1_RESET_DEVICEID 0x00U
#define D1_RESET_MS 50U
#define D1_DMA_TIMEOUT_MS 1000U
#define D1_DAA_TIMEOUT_MS 5000U
#define D1_CACHE_LINE 32U

extern I3C_HandleTypeDef hi3c1;

static const uint8_t addresses[D1_COUNT] = {0x2a, 0x2b};
static volatile d1_irq_sample_t irq[D1_COUNT];

static unsigned bus_number(const I3C_HandleTypeDef *bus) {
    return bus == &hi3c1 ? 1U : 2U;
}

static uint8_t selected_on_bus(uint8_t selected, const I3C_HandleTypeDef *bus) {
    uint8_t mask = 0U;
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (vl53l9_get_device(id)->bus == bus) mask |= selected & (1U << id);
    }
    return mask;
}

typedef struct {
    uint64_t pid;
    uint32_t counter, daa_completed_ms;
    uint32_t verified_ms;
    uint8_t fsm, command, command_error, ready;
    bool daa_completed, dma_verified;
    bool standby_sampled;
    uint8_t calibration[VL53L9_CALIB_DATA_SIZE];
} sensor_state_t;

static sensor_state_t sensors[D1_COUNT];
/* One isolated cache line per sensor for the read-only DMA proof. */
_Alignas(D1_CACHE_LINE) static uint8_t dma_probe[D1_COUNT][D1_CACHE_LINE];
static bool started;
static uint64_t last_daa_payload[D1_COUNT];
static uint32_t run_started_ms;

typedef enum {
    HEALTH_XSHUT,
    HEALTH_VOLATILE,
    HEALTH_DAA_SDR,
    HEALTH_BEFORE_INIT,
    HEALTH_AFTER_INIT,
    HEALTH_CALIBRATION,
    HEALTH_DMA,
    HEALTH_STANDBY,
    HEALTH_STEP_COUNT,
} health_operation_t;

typedef struct {
    uint32_t start_ms, end_ms;
    uint32_t status_state, status_hal, code_state, code_hal;
    int status_rc, code_rc;
    uint16_t code;
    uint8_t status;
    bool sampled;
} health_step_t;

typedef struct {
    health_step_t steps[HEALTH_STEP_COUNT];
    const health_step_t *first_status;
    const health_step_t *first_code;
} health_trace_t;

static health_trace_t health[D1_COUNT];

static const char *const health_operations[HEALTH_STEP_COUNT] = {
    [HEALTH_XSHUT] = "after_xshut",
    [HEALTH_VOLATILE] = "after_volatile",
    [HEALTH_DAA_SDR] = "after_daa_sdr",
    [HEALTH_BEFORE_INIT] = "before_init",
    [HEALTH_AFTER_INIT] = "after_init",
    [HEALTH_CALIBRATION] = "after_calibration",
    [HEALTH_DMA] = "after_dma",
    [HEALTH_STANDBY] = "standby",
};

static int sample_health(uint8_t id, health_operation_t op) {
    vl53l9_device_t *dev = vl53l9_get_device(id);
    const I3C_HandleTypeDef *bus = dev->bus;
    health_trace_t *trace = &health[id];
    health_step_t *step = &trace->steps[op];
    step->start_ms = HAL_GetTick() - run_started_ms;
    step->status_rc = vl53l9_read8(dev, VL53L9_REGADDR_ERROR_STATUS, &step->status);
    step->status_state = bus->State;
    step->status_hal = bus->ErrorCode;
    step->code_rc = vl53l9_read16(dev, VL53L9_REGADDR_ERROR_CODE, &step->code);
    step->code_state = bus->State;
    step->code_hal = bus->ErrorCode;
    step->end_ms = HAL_GetTick() - run_started_ms;
    step->sampled = true;
    if (!step->status_rc && step->status && !trace->first_status) trace->first_status = step;
    if (!step->code_rc && step->code && !trace->first_code) trace->first_code = step;
    if (step->status_rc) return step->status_rc;
    if (step->code_rc) return step->code_rc;
    return step->status || step->code ? VL53L9_ERROR_INVALID_STATE : 0;
}

static void print_health_trace(uint8_t id) {
    const health_trace_t *trace = &health[id];
    if (!trace->steps[HEALTH_XSHUT].sampled) return;
    for (unsigned op = 0; op < HEALTH_STEP_COUNT; ++op) {
        const health_step_t *step = &trace->steps[op];
        if (!step->sampled) continue;
        printf("[D1 HEALTH] id=%c op=%s t_ms=%lu..%lu status_rc=%d status_state=0x%02lx status_hal=0x%08lx "
               "code_rc=%d code_state=0x%02lx code_hal=0x%08lx",
               'A' + id, health_operations[op], (unsigned long)step->start_ms, (unsigned long)step->end_ms,
               step->status_rc, (unsigned long)step->status_state, (unsigned long)step->status_hal,
               step->code_rc, (unsigned long)step->code_state, (unsigned long)step->code_hal);
        if (!step->status_rc) printf(" sensor_error=0x%02x", (unsigned)step->status);
        if (!step->code_rc) printf(" fw_error=0x%04x", (unsigned)step->code);
        printf(" bus=I3C%u\n", bus_number(vl53l9_get_device(id)->bus));
    }
    printf("[D1 HEALTH FIRST] id=%c status_op=%s", 'A' + id,
           trace->first_status ? health_operations[trace->first_status - trace->steps] : "none");
    if (trace->first_status) printf(" sensor_error=0x%02x", (unsigned)trace->first_status->status);
    printf(" code_op=%s", trace->first_code ? health_operations[trace->first_code - trace->steps] : "none");
    if (trace->first_code) printf(" fw_error=0x%04x", (unsigned)trace->first_code->code);
    putchar('\n');
}

typedef enum {
    LEGACY_XSHUT_RELEASE,
    LEGACY_INITIAL_MODEL,
    LEGACY_INITIAL_CONFIG,
    LEGACY_INITIAL_FSM,
    LEGACY_PROGRAM_CONFIG,
    LEGACY_POST_MODEL,
    LEGACY_POST_CONFIG,
    LEGACY_DEFAULT_ABSENT,
    LEGACY_STEP_COUNT,
} legacy_operation_t;

typedef struct {
    int rc;
    uint32_t state;
    uint32_t hal_error;
    uint32_t value;
    uint8_t instance;
    bool attempted;
} legacy_step_t;

static void record_legacy_step(legacy_step_t *step, const I3C_HandleTypeDef *bus,
                               int rc, uint32_t value, uint8_t instance) {
    if (step == NULL) return;
    *step = (legacy_step_t){
        .rc = rc, .state = bus->State, .hal_error = bus->ErrorCode, .attempted = true,
        .value = rc == 0 ? value : 0,
        .instance = rc == 0 ? instance : 0,
    };
}

static void print_legacy_trace(uint8_t id, const legacy_step_t steps[LEGACY_STEP_COUNT]) {
    static const char *const operations[LEGACY_STEP_COUNT] = {
        [LEGACY_XSHUT_RELEASE] = "xshut_release",
        [LEGACY_INITIAL_MODEL] = "initial_get_device_id",
        [LEGACY_INITIAL_CONFIG] = "initial_get_com_config",
        [LEGACY_INITIAL_FSM] = "initial_read_system_fsm",
        [LEGACY_PROGRAM_CONFIG] = "set_com_config",
        [LEGACY_POST_MODEL] = "post_get_device_id",
        [LEGACY_POST_CONFIG] = "post_get_com_config",
        [LEGACY_DEFAULT_ABSENT] = "default_address_absence",
    };
    for (unsigned op = 0; op < LEGACY_STEP_COUNT; ++op) {
        const legacy_step_t *step = &steps[op];
        if (!step->attempted) continue;
        unsigned address = (op == LEGACY_POST_MODEL || op == LEGACY_POST_CONFIG)
                               ? addresses[id] : VL53L9_DEFAULT_7BIT_ADDRESS;
        printf("[D1 LEGACY TRACE] id=%c op=%s addr=0x%02x rc=%d state=0x%02lx hal_error=0x%08lx",
               'A' + id, operations[op], address, step->rc,
               (unsigned long)step->state, (unsigned long)step->hal_error);
        if (op == LEGACY_PROGRAM_CONFIG) {
            printf(" requested_addr=0x%02x requested_instance=%u", (unsigned)addresses[id], id + 1U);
        }
        if (step->rc == 0) {
            switch (op) {
                case LEGACY_XSHUT_RELEASE:
                    printf(" host_pad_high=1");
                    break;
                case LEGACY_INITIAL_MODEL:
                case LEGACY_POST_MODEL:
                    printf(" model=0x%08lx expected_model=0x%08lx",
                           (unsigned long)step->value, D1_MODEL_ID);
                    break;
                case LEGACY_INITIAL_CONFIG:
                case LEGACY_POST_CONFIG:
                    printf(" deviceid=0x%02lx instance=%u expected_deviceid=0x%02x expected_instance=%u",
                           (unsigned long)step->value, (unsigned)step->instance,
                           op == LEGACY_INITIAL_CONFIG ? D1_RESET_DEVICEID : address,
                           op == LEGACY_INITIAL_CONFIG ? 0U : id + 1U);
                    break;
                case LEGACY_INITIAL_FSM:
                    printf(" fsm=%lu expected_fsm=1", (unsigned long)step->value);
                    break;
                case LEGACY_DEFAULT_ABSENT:
                    printf(" absent=1");
                    break;
                default:
                    break;
            }
        }
        printf(" bus=I3C%u\n", bus_number(vl53l9_get_device(id)->bus));
    }
}

void d1_record_falling(uint16_t pin) {
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (vl53l9_get_device(id)->intr.pin == pin) {
            ++irq[id].generation;
            irq[id].tick_ms = HAL_GetTick();
            return;
        }
    }
}

d1_irq_sample_t d1_sample_irq(uint8_t id) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    d1_irq_sample_t sample = irq[id];
    __set_PRIMASK(primask);
    return sample;
}

static int fail(const char *phase, int id, int rc) {
    const I3C_HandleTypeDef *bus = id < 0 ? &hi3c1 : vl53l9_get_device((uint8_t)id)->bus;
    unsigned number = bus_number(bus);
    uint32_t state = bus->State;
    uint32_t error = bus->ErrorCode;
    uint32_t dma_ctrl = bus->hdmacr ? bus->hdmacr->ErrorCode : 0;
    uint32_t dma_rx = bus->hdmarx ? bus->hdmarx->ErrorCode : 0;
    uint64_t payload = last_daa_payload[number - 1U];
    /* Even if a failed DMA start left ownership pending, this is terminal.
     * Keep both DMA allocations and controller storage reserved until MCU reset. */
    int reset_a = d1_set_xshut(D1_SENSOR_A, false);
    int reset_b = d1_set_xshut(D1_SENSOR_B, false);
    printf("[D1 FAIL] phase=%s id=%d rc=%d state=0x%lx i3c=0x%lx ctrl=0x%lx rx=0x%lx "
           "hold_a_rc=%d hold_b_rc=%d last_entdaa_payload=0x%08lx%08lx bus=I3C%u\n",
           phase, id, rc, (unsigned long)state, (unsigned long)error, (unsigned long)dma_ctrl,
           (unsigned long)dma_rx, reset_a, reset_b, (unsigned long)(payload >> 32),
           (unsigned long)(uint32_t)payload, number);
    return rc ? rc : VL53L9_ERROR_INVALID_STATE;
}

static int verify_identity(vl53l9_device_t *dev, uint8_t expected_deviceid, uint8_t expected_instance,
                           legacy_step_t *model_step, legacy_step_t *config_step) {
    uint32_t model = 0;
    uint8_t deviceid = 0, pid_instance = 0;
    int rc = vl53l9_get_device_id(dev, &model);
    record_legacy_step(model_step, dev->bus, rc, model, 0);
    if (!rc) {
        rc = vl53l9_get_com_config(dev, &deviceid, &pid_instance);
        record_legacy_step(config_step, dev->bus, rc, deviceid, pid_instance);
    }
    if (rc) return rc;
    if (model != D1_MODEL_ID || deviceid != expected_deviceid || pid_instance != expected_instance)
        return VL53L9_ERROR_INVALID_STATE;
    return 0;
}

static int provision(uint8_t id, bool identity_first, legacy_step_t steps[LEGACY_STEP_COUNT]) {
    vl53l9_device_t *dev = vl53l9_get_device(id);
    const uint8_t address = addresses[id];
    const uint8_t instance = id + 1U;

    int rc = d1_set_xshut(id, true);
    record_legacy_step(&steps[LEGACY_XSHUT_RELEASE], dev->bus, rc, 0, 0);
    if (rc) return rc;
    HAL_Delay(D1_RESET_MS);
    dev->bus_property |= PLATFORM_BUS_PROPERTY_I3C_LEGACY;
    if (!identity_first) {
        rc = sample_health(id, HEALTH_XSHUT);
        if (rc) return rc;
    }
    rc = verify_identity(dev, D1_RESET_DEVICEID, 0,
                         &steps[LEGACY_INITIAL_MODEL], &steps[LEGACY_INITIAL_CONFIG]);
    uint8_t fsm = 0;
    if (!rc) {
        rc = vl53l9_read8(dev, VL53L9_REGADDR_SYSTEM_FSM, &fsm);
        record_legacy_step(&steps[LEGACY_INITIAL_FSM], dev->bus, rc, fsm, 0);
    }
    if (!rc && fsm != 1U) rc = VL53L9_ERROR_INVALID_STATE; /* Ready to boot. */
    /* Both read orders require clean health before any volatile address writes. */
    if (!rc && identity_first) rc = sample_health(id, HEALTH_XSHUT);
    if (!rc) {
        rc = vl53l9_set_com_config(dev, address, instance);
        record_legacy_step(&steps[LEGACY_PROGRAM_CONFIG], dev->bus, rc, 0, 0);
    }
    if (rc) return rc;

    dev->address = address;
    dev->instance_id = instance;
    rc = verify_identity(dev, address, instance, &steps[LEGACY_POST_MODEL], &steps[LEGACY_POST_CONFIG]);
    if (!rc) {
        rc = d1_legacy_address_absent(id, VL53L9_DEFAULT_7BIT_ADDRESS);
        record_legacy_step(&steps[LEGACY_DEFAULT_ABSENT], dev->bus, rc, 0, 0);
    }
    return rc ? rc : sample_health(id, HEALTH_VOLATILE);
}

static int assign_dynamic(I3C_HandleTypeDef *bus, uint8_t selected) {
    uint8_t seen = 0;
    uint32_t option = I3C_RSTDAA_THEN_ENTDAA;
    for (unsigned call = 0; call <= (unsigned)__builtin_popcount(selected); ++call) {
        uint64_t payload = 0;
        HAL_StatusTypeDef status = HAL_I3C_Ctrl_DynAddrAssign(bus, &payload, option, D1_DAA_TIMEOUT_MS);
        if (bus->ErrorCode != HAL_I3C_ERROR_NONE)
            return VL53L9_ERROR_INVALID_OPERATION;
        if (status == HAL_OK)
            return seen == selected ? 0 : VL53L9_ERROR_INVALID_STATE;
        if (status != HAL_BUSY)
            return status == HAL_TIMEOUT ? VL53L9_ERROR_TIMEOUT : VL53L9_ERROR_INVALID_OPERATION;

        last_daa_payload[bus_number(bus) - 1U] = payload;
        I3C_ENTDAAPayloadTypeDef info = {0};
        if (HAL_I3C_Get_ENTDAA_Payload_Info(bus, payload, &info) != HAL_OK)
            return VL53L9_ERROR_INVALID_OPERATION;
        unsigned instance = info.PID.MIPIID;
        if (instance == 0U || instance > D1_COUNT || info.PID.IDTSEL != 0U || !info.PID.MIPIMID)
            return VL53L9_ERROR_INVALID_STATE;
        uint8_t id = (uint8_t)(instance - 1U);
        unsigned bit = 1U << id;
        if (!(selected & bit) || (seen & bit)) return VL53L9_ERROR_INVALID_STATE;
        if (HAL_I3C_Ctrl_SetDynAddr(bus, addresses[id]) != HAL_OK)
            return VL53L9_ERROR_INVALID_OPERATION;
        sensors[id].pid = __builtin_bswap64(payload) >> 16;
        seen |= bit;
        option = I3C_ONLY_ENTDAA;
    }
    return VL53L9_ERROR_INVALID_STATE;
}

static int verify_dma(uint8_t id) {
    vl53l9_device_t *dev = vl53l9_get_device(id);
    int rc = platform_acknowledge_event(id, PLATFORM_I3C_DMA_RX_EVT);
    if (!rc) rc = platform_i3c_dma_rx_prepare(dev, dma_probe[id], sizeof dma_probe[id]);
    if (!rc) rc = vl53l9_read_async(dev, VL53L9_REGADDR_MODEL_ID, dma_probe[id], sizeof(uint32_t));
    if (!rc) rc = platform_wait_for_event(id, PLATFORM_I3C_DMA_RX_EVT, D1_DMA_TIMEOUT_MS);
    if (!rc) rc = platform_acknowledge_event(id, PLATFORM_I3C_DMA_RX_EVT);
    if (!rc) rc = platform_i3c_dma_rx_finish(dev, true);
    if (rc) return rc;

    uint32_t model;
    memcpy(&model, dma_probe[id], sizeof model);
    if (model != D1_MODEL_ID) return VL53L9_ERROR_INVALID_STATE;
    sensors[id].dma_verified = true;
    return 0;
}

static int verify_standby(uint8_t id) {
    vl53l9_device_t *dev = vl53l9_get_device(id);
    sensor_state_t *sensor = &sensors[id];
    int rc = verify_identity(dev, addresses[id], id + 1U, NULL, NULL);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_SYSTEM_FSM, &sensor->fsm);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_COMMAND, &sensor->command);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_COMMAND_ERROR, &sensor->command_error);
    if (!rc) rc = vl53l9_read8(dev, VL53L9_REGADDR_FRAME_READY, &sensor->ready);
    if (!rc) rc = sample_health(id, HEALTH_STANDBY);
    if (!rc) rc = vl53l9_read32(dev, VL53L9_REGADDR_FRAME_COUNTER, &sensor->counter);
    if (rc) return rc;
    sensor->verified_ms = HAL_GetTick();
    sensor->standby_sampled = true;
    return sensor->fsm == 2U && !sensor->command && !sensor->command_error &&
                   !(sensor->ready & VL53L9_REGFIELD_FRAME_READY) ? 0 : VL53L9_ERROR_INVALID_STATE;
}

static int bring_up(uint8_t selected, d1_start_mode_t mode, legacy_step_t trace[D1_COUNT][LEGACY_STEP_COUNT]) {
    bool identity_first = mode != D1_START_HEALTH_FIRST;
    if (!selected || (selected & ~D1_MASK_BOTH) || (identity_first && selected != D1_MASK_A))
        return fail("mode", -1, VL53L9_ERROR_INVALID_PARAM);
    int reset_a = d1_set_xshut(D1_SENSOR_A, false);
    int reset_b = d1_set_xshut(D1_SENSOR_B, false);
    if (reset_a || reset_b) return fail("hold_reset", reset_a ? D1_SENSOR_A : D1_SENSOR_B,
                                        reset_a ? reset_a : reset_b);
    HAL_Delay(D1_RESET_MS);
    int rc;
    if (mode != D1_START_IDENTITY_NO_PREPROBES) {
        uint8_t remaining = selected;
        for (uint8_t id = 0; id < D1_COUNT; ++id) {
            if (!(remaining & (1U << id))) continue;
            rc = d1_legacy_address_absent(id, VL53L9_DEFAULT_7BIT_ADDRESS);
            if (!rc) rc = d1_legacy_address_absent(id, addresses[D1_SENSOR_A]);
            if (!rc) rc = d1_legacy_address_absent(id, addresses[D1_SENSOR_B]);
            if (rc) return fail("bus_not_isolated", id, rc);
            remaining &= ~selected_on_bus(remaining, vl53l9_get_device(id)->bus);
        }
    }

    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (!(selected & (1U << id))) continue;
        vl53l9_device_t *dev = vl53l9_get_device(id);
        dev->address = VL53L9_DEFAULT_7BIT_ADDRESS;
        dev->instance_id = 0;
        rc = provision(id, identity_first, trace[id]);
        if (rc) return fail("legacy", id, rc);
    }
    /* Re-read every move with all selected targets awake before the bus-local DAA. */
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (!(selected & (1U << id))) continue;
        vl53l9_device_t *dev = vl53l9_get_device(id);
        rc = verify_identity(dev, addresses[id], id + 1U, NULL, NULL);
        if (rc) return fail("legacy_readback", id, rc);
        dev->bus_property &= ~PLATFORM_BUS_PROPERTY_I3C_LEGACY;
    }
    uint8_t remaining = selected;
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (!(remaining & (1U << id))) continue;
        I3C_HandleTypeDef *bus = vl53l9_get_device(id)->bus;
        uint8_t members = selected_on_bus(remaining, bus);
        rc = assign_dynamic(bus, members);
        if (rc) return fail("entdaa", id, rc);
        uint32_t completed_ms = HAL_GetTick() - run_started_ms;
        for (uint8_t member = 0; member < D1_COUNT; ++member) {
            if (!(members & (1U << member))) continue;
            sensors[member].daa_completed = true;
            sensors[member].daa_completed_ms = completed_ms;
        }
        rc = d1_set_sdr_timing(id);
        if (rc) return fail("sdr_timing", id, rc);
        remaining &= ~members;
    }
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (!(selected & (1U << id))) continue;
        vl53l9_device_t *dev = vl53l9_get_device(id);
        /* Keep private reads at the normal SDR timing, after ENTDAA has ended. */
        rc = sample_health(id, HEALTH_DAA_SDR);
        if (rc) return fail("health_daa_sdr", id, rc);
        rc = verify_identity(dev, addresses[id], id + 1U, NULL, NULL);
        if (rc) return fail("dynamic_readback", id, rc);
        rc = sample_health(id, HEALTH_BEFORE_INIT);
        if (rc) return fail("health_before_init", id, rc);
        rc = vl53l9_init(dev);
        if (rc) return fail("init", id, rc);
        rc = sample_health(id, HEALTH_AFTER_INIT);
        if (rc) return fail("health_after_init", id, rc);
        rc = vl53l9_get_calib_data(dev, sensors[id].calibration);
        if (rc) return fail("calibration", id, rc);
        rc = sample_health(id, HEALTH_CALIBRATION);
        if (rc) return fail("health_calibration", id, rc);
    }
    /* Verify each standby device after all selected sensors have booted. */
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (!(selected & (1U << id))) continue;
        rc = verify_dma(id);
        if (rc) return fail("dma_model_read", id, rc);
        rc = sample_health(id, HEALTH_DMA);
        if (rc) return fail("health_dma", id, rc);
        rc = verify_standby(id);
        if (rc) return fail("standby", id, rc);
    }
    return 0;
}

int d1_bring_up(uint8_t selected, d1_start_mode_t mode) {
    if (started) return VL53L9_ERROR_INVALID_OPERATION;
    started = true;
    run_started_ms = HAL_GetTick();
    legacy_step_t trace[D1_COUNT][LEGACY_STEP_COUNT] = {0};
    int rc = bring_up(selected, mode, trace);
    /* Keep UART output out of provisioning and out of the XSHUT failure path. */
    if (selected == D1_MASK_A) {
        printf("[D1 ORDER] id=A order=%s\n", mode == D1_START_HEALTH_FIRST ? "health_first" : "identity_first");
        if (mode == D1_START_IDENTITY_NO_PREPROBES) {
            puts("[D1 ISOLATION] id=A pre_release_probes=skipped");
        }
    }
    for (uint8_t id = 0; id < D1_COUNT; ++id) {
        if (!(selected & (1U << id))) continue;
        const sensor_state_t *sensor = &sensors[id];
        const I3C_HandleTypeDef *bus = vl53l9_get_device(id)->bus;
        unsigned number = bus_number(bus);
        if (health[id].steps[HEALTH_VOLATILE].sampled) {
            printf("[D1 LEGACY] id=%c addr=0x%02x instance=%u default_absent=1\n",
                   'A' + id, (unsigned)addresses[id], id + 1U);
        }
        if (sensor->daa_completed) {
            printf("[D1 ENTDAA] id=%c dynamic=0x%02x pid=%04lx%08lx instance=%u t_ms=%lu bus=I3C%u\n",
                   'A' + id, (unsigned)addresses[id], (unsigned long)(sensor->pid >> 32),
                   (unsigned long)(uint32_t)sensor->pid, id + 1U, (unsigned long)sensor->daa_completed_ms, number);
        }
        if (health[id].steps[HEALTH_CALIBRATION].sampled) {
            printf("[D1 BOOT] id=%c dynamic=0x%02x calibration_bytes=%u bus=I3C%u\n",
                   'A' + id, (unsigned)addresses[id], (unsigned)sizeof sensor->calibration, number);
        }
        if (sensor->standby_sampled) {
            const health_step_t *sample = &health[id].steps[HEALTH_STANDBY];
            d1_irq_sample_t interrupt = d1_sample_irq(id);
            printf("[D1 STANDBY] id=%c dynamic=0x%02x fsm=%u cmd=%u cmd_error=%u ready=0x%02x "
                   "sensor_error=0x%02x fw_error=0x%04x frame=%lu t_ms=%lu irq=%lu irq_ms=%lu dma_verified=%u bus=I3C%u\n",
                   'A' + id, (unsigned)addresses[id], (unsigned)sensor->fsm, (unsigned)sensor->command,
                   (unsigned)sensor->command_error, (unsigned)sensor->ready, (unsigned)sample->status,
                   (unsigned)sample->code, (unsigned long)sensor->counter,
                   (unsigned long)sensor->verified_ms, (unsigned long)interrupt.generation,
                   (unsigned long)interrupt.tick_ms, (unsigned)sensor->dma_verified, number);
        }
        print_legacy_trace(id, trace[id]);
        print_health_trace(id);
#ifdef D1_DUAL_I3C
        printf("[D1 CONTROLLER] id=%c bus=I3C%u state=0x%lx error=0x%lx\n",
               'A' + id, number, (unsigned long)bus->State, (unsigned long)bus->ErrorCode);
#endif
    }
    if (!rc) {
        unsigned first = selected & D1_MASK_A ? D1_SENSOR_A : D1_SENSOR_B;
        const I3C_HandleTypeDef *bus = vl53l9_get_device(first)->bus;
        printf("[D1 PASS] mask=0x%x standby=1 i3c=0x%lx\n",
               (unsigned)selected, (unsigned long)bus->ErrorCode);
    }
    return rc;
}
