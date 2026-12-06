#include "diagnostic.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"

#include <inttypes.h>
#include <stdio.h>

#define SENSOR_B_XSHUT GPIO_PIN_0
#define MOVED_ADDRESS 0x2BU
#define SENSOR_INSTANCE 2U
#define MODEL_ID UINT32_C(0x53334C39)
#define RESET_MS 50U
#define LEGACY_TIMEOUT_MS 100U
#define DAA_TIMEOUT_MS 5000U

extern I3C_HandleTypeDef hi3c2;
extern UART_HandleTypeDef hlpuart1;

static vl53l9_device_t sensor = {
    .bus = &hi3c2,
    .bus_type = PLATFORM_BUS_I3C,
    .bus_property = PLATFORM_BUS_PROPERTY_I3C_LEGACY,
    .address = VL53L9_DEFAULT_7BIT_ADDRESS,
    .vdda = VDDA_2V8, .vddio = VDDIO_1V8, .ext_clock = 10000000U,
};

typedef struct {
    uint32_t ms, state, error, EVR, SER, CFGR, IER, TIMINGR0, TIMINGR1;
    uint32_t GPIOH_IDR, GPIOD_IDR, tx_left, rx_left;
} snapshot_t;

typedef struct {
    const char *leg;
    uint32_t control, count;
    uint16_t reg;
    uint8_t address, ccc;
    bool reg_valid, control_valid;
} frame_t;

typedef struct {
    const char *op;
    uint32_t ms, state, error, value, second;
    int rc, hal_rc;
    uint8_t value_count;
    bool expected_nack;
} step_t;

static struct {
    step_t step;
    frame_t frame;
    snapshot_t pre, first, post;
    bool first_valid;
} trace;
/* One run per reset, with 22 entries on the complete DAA path. */
static step_t steps[22];
static unsigned steps_used;
static uint32_t started_ms;
static uint64_t daa_payload;

static snapshot_t sample(uint32_t evr)
{
    return (snapshot_t){
        .ms = HAL_GetTick() - started_ms, .state = hi3c2.State, .error = hi3c2.ErrorCode,
        .EVR = evr, .SER = I3C2->SER, .CFGR = I3C2->CFGR, .IER = I3C2->IER,
        .TIMINGR0 = I3C2->TIMINGR0, .TIMINGR1 = I3C2->TIMINGR1,
        .GPIOH_IDR = GPIOH->IDR, .GPIOD_IDR = GPIOD->IDR,
        .tx_left = hi3c2.TxXferCount, .rx_left = hi3c2.RxXferCount,
    };
}

static void begin(const char *operation)
{
    trace.step = (step_t){.op = operation, .hal_rc = -1};
    trace.frame = (frame_t){.address = sensor.address};
    trace.pre = sample(I3C2->EVR);
    trace.first_valid = false;
}

static int finish(int rc, uint8_t count, uint32_t value, uint32_t second)
{
    trace.post = sample(I3C2->EVR);
    if (!rc && trace.first_valid && !trace.step.expected_nack) rc = VL53L9_ERROR_INVALID_OPERATION;
    trace.step.ms = trace.post.ms;
    trace.step.state = trace.post.state;
    trace.step.error = trace.post.error;
    trace.step.rc = rc;
    trace.step.value_count = count;
    trace.step.value = value;
    trace.step.second = second;
    if (steps_used == sizeof steps / sizeof steps[0]) return VL53L9_ERROR_INVALID_OPERATION;
    steps[steps_used++] = trace.step;
    return rc;
}

void i3c2_diag_latch(const I3C_HandleTypeDef *bus, bool failed)
{
    if (bus != &hi3c2 || trace.step.op == NULL || trace.first_valid) return;
    uint32_t evr = I3C2->EVR;
    if (failed || (evr & I3C_EVR_ERRF)) {
        trace.first = sample(evr);
        trace.first_valid = true;
    }
}

void i3c2_diag_ccc(uint32_t command)
{
    if (trace.first_valid) return;
    trace.frame = (frame_t){
        .leg = "broadcast_write", .address = 0x7E, .ccc = (uint8_t)command,
    };
    trace.pre = sample(I3C2->EVR);
}

HAL_StatusTypeDef __real_HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *, const I3C_CCCTypeDef *,
    const I3C_PrivateTypeDef *, I3C_XferTypeDef *, uint8_t, uint32_t);
HAL_StatusTypeDef __real_HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);
HAL_StatusTypeDef __real_HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);

HAL_StatusTypeDef __wrap_HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *bus, const I3C_CCCTypeDef *ccc,
    const I3C_PrivateTypeDef *desc, I3C_XferTypeDef *xfer, uint8_t count, uint32_t option)
{
    bool read = desc->Direction == HAL_I3C_DIRECTION_READ;
    trace.frame.address = desc->TargetAddr;
    trace.frame.count = read ? desc->RxBuf.Size : desc->TxBuf.Size;
    trace.frame.leg = "add_descriptor";
    trace.frame.control_valid = false;
    if (!read) {
        trace.frame.reg_valid = desc->TxBuf.Size >= 2U;
        if (trace.frame.reg_valid) {
            const uint8_t *bytes = desc->TxBuf.pBuffer;
            trace.frame.reg = (uint16_t)((uint16_t)bytes[0] << 8 | bytes[1]);
        }
    }
    trace.pre = sample(I3C2->EVR);
    HAL_StatusTypeDef rc = __real_HAL_I3C_AddDescToFrame(bus, ccc, desc, xfer, count, option);
    trace.step.hal_rc = rc;
    if (rc == HAL_OK) {
        trace.frame.control = xfer->CtrlBuf.pBuffer[0];
        trace.frame.control_valid = true;
    }
    return rc;
}

HAL_StatusTypeDef __wrap_HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer,
                                               uint32_t timeout)
{
    trace.frame.leg = trace.frame.count == 0U ? "address_probe" :
                      trace.frame.count == 2U ? "index_tx" : "register_tx";
    trace.pre = sample(I3C2->EVR);
    HAL_StatusTypeDef rc = __real_HAL_I3C_Ctrl_Transmit(bus, xfer, timeout);
    trace.step.hal_rc = rc;
    return rc == HAL_OK && trace.first_valid ? HAL_ERROR : rc;
}

HAL_StatusTypeDef __wrap_HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *bus, I3C_XferTypeDef *xfer,
                                              uint32_t timeout)
{
    trace.frame.leg = "data_rx";
    trace.pre = sample(I3C2->EVR);
    HAL_StatusTypeDef rc = __real_HAL_I3C_Ctrl_Receive(bus, xfer, timeout);
    trace.step.hal_rc = rc;
    return rc == HAL_OK && trace.first_valid ? HAL_ERROR : rc;
}

static int probe_absent(const char *operation, uint8_t address)
{
    uint8_t unused = 0;
    uint32_t control = 0, status = 0;
    I3C_PrivateTypeDef desc = {address, {&unused, 0}, {NULL, 0}, HAL_I3C_DIRECTION_WRITE};
    I3C_XferTypeDef xfer = {{&control, 1}, {&status, 1}, {&unused, 0}, {NULL, 0}};
    begin(operation);
    HAL_StatusTypeDef hal = HAL_I3C_AddDescToFrame(&hi3c2, NULL, &desc, &xfer, 1,
                                                  I2C_PRIVATE_WITHOUT_ARB_STOP);
    if (hal != HAL_OK) return finish(VL53L9_ERROR_INVALID_OPERATION, 0, 0, 0);
    hal = HAL_I3C_Ctrl_Transmit(&hi3c2, &xfer, LEGACY_TIMEOUT_MS);
    trace.step.expected_nack = hal == HAL_ERROR && hi3c2.ErrorCode == HAL_I3C_ERROR_ADDRESS_NACK &&
                               hi3c2.State == HAL_I3C_STATE_READY;
    int rc = trace.step.expected_nack ? 0 :
             hal == HAL_OK ? VL53L9_ERROR_INVALID_STATE : VL53L9_ERROR_INVALID_OPERATION;
    return finish(rc, 1, address, 0);
}

static int health(const char *status_op, const char *code_op)
{
    uint8_t status = 0;
    uint16_t code = 0;
    begin(status_op);
    int read_rc = vl53l9_read8(&sensor, VL53L9_REGADDR_ERROR_STATUS, &status);
    int rc = finish(read_rc, read_rc == 0, status, 0);
    if (rc) return rc;

    begin(code_op);
    read_rc = vl53l9_read16(&sensor, VL53L9_REGADDR_ERROR_CODE, &code);
    rc = finish(read_rc, read_rc == 0, code, 0);
    if (rc) return rc;
    if (status || code) {
        begin("sensor_health");
        return finish(VL53L9_ERROR_INVALID_STATE, 2, status, code);
    }
    return 0;
}

static int identity(const char *model_op, const char *config_op, uint8_t id, uint8_t instance)
{
    uint32_t model = 0;
    uint8_t deviceid = 0, actual_instance = 0;
    begin(model_op);
    int read_rc = vl53l9_get_device_id(&sensor, &model);
    int rc = finish(read_rc ? read_rc : model == MODEL_ID ? 0 : VL53L9_ERROR_INVALID_STATE,
                    read_rc == 0, model, 0);
    if (rc) return rc;

    begin(config_op);
    read_rc = vl53l9_get_com_config(&sensor, &deviceid, &actual_instance);
    bool matches = deviceid == id && actual_instance == instance;
    return finish(read_rc ? read_rc : matches ? 0 : VL53L9_ERROR_INVALID_STATE,
                  read_rc ? 0 : 2, deviceid, actual_instance);
}

static int assign_dynamic(void)
{
    uint64_t payload = 0;
    begin("rstdaa_then_entdaa");
    HAL_StatusTypeDef hal = HAL_I3C_Ctrl_DynAddrAssign(&hi3c2, &payload, I3C_RSTDAA_THEN_ENTDAA,
                                                       DAA_TIMEOUT_MS);
    trace.step.hal_rc = hal;
    if (hi3c2.ErrorCode || trace.first_valid || hal != HAL_BUSY ||
        hi3c2.State != HAL_I3C_STATE_BUSY_DAA || payload == 0U) {
        int rc = hal == HAL_OK && !hi3c2.ErrorCode && !trace.first_valid ?
                 VL53L9_ERROR_INVALID_STATE : VL53L9_ERROR_INVALID_OPERATION;
        return finish(rc, 0, 0, 0);
    }
    daa_payload = payload;
    int rc = finish(0, 0, 0, 0);
    if (rc) return rc;

    begin("decode_entdaa_payload");
    I3C_ENTDAAPayloadTypeDef info = {0};
    hal = HAL_I3C_Get_ENTDAA_Payload_Info(&hi3c2, payload, &info);
    trace.step.hal_rc = hal;
    rc = finish(hal == HAL_OK && info.PID.MIPIID == SENSOR_INSTANCE &&
                info.PID.IDTSEL == 0U && info.PID.MIPIMID ?
                0 : VL53L9_ERROR_INVALID_STATE, hal == HAL_OK, info.PID.MIPIID, 0);
    if (rc) return rc;

    begin("assign_dynamic_address");
    hal = HAL_I3C_Ctrl_SetDynAddr(&hi3c2, MOVED_ADDRESS);
    trace.step.hal_rc = hal;
    rc = finish(hal == HAL_OK ? 0 : VL53L9_ERROR_INVALID_OPERATION, hal == HAL_OK,
                MOVED_ADDRESS, 0);
    if (rc) return rc;

    /* Continue the open ENTDAA session until HAL reports frame completion. */
    begin("finish_entdaa");
    trace.frame = (frame_t){.leg = "continue_entdaa", .address = 0x7E, .ccc = 0x07};
    payload = 0;
    hal = HAL_I3C_Ctrl_DynAddrAssign(&hi3c2, &payload, I3C_ONLY_ENTDAA, DAA_TIMEOUT_MS);
    trace.step.hal_rc = hal;
    return finish(hal == HAL_OK && hi3c2.State == HAL_I3C_STATE_READY && !hi3c2.ErrorCode ?
                  0 : VL53L9_ERROR_INVALID_OPERATION, 0, 0, 0);
}

static int set_b_reset(GPIO_PinState level, const char *operation)
{
    begin(operation);
    if (HAL_GPIO_ReadPin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin) != GPIO_PIN_RESET)
        return finish(VL53L9_ERROR_INVALID_STATE, 0, 0, 0);
    HAL_GPIO_WritePin(GPIOD, SENSOR_B_XSHUT, level);
    uint32_t started = HAL_GetTick();
    do {
        if (HAL_GPIO_ReadPin(GPIOD, SENSOR_B_XSHUT) == level &&
            HAL_GPIO_ReadPin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin) == GPIO_PIN_RESET) {
            return finish(0, 1, level, 0);
        }
    } while ((uint32_t)(HAL_GetTick() - started) < 2U);
    return finish(VL53L9_ERROR_INVALID_STATE, 0, 0, 0);
}

static int run(uint8_t key)
{
    int rc = set_b_reset(GPIO_PIN_RESET, "hold_both_reset");
    if (rc) return rc;
    HAL_Delay(RESET_MS);
    if ((rc = probe_absent("held_reset_probe_29", VL53L9_DEFAULT_7BIT_ADDRESS)) ||
        (rc = probe_absent("held_reset_probe_2a", 0x2A)) ||
        (rc = probe_absent("held_reset_probe_2b", MOVED_ADDRESS)) ||
        (rc = set_b_reset(GPIO_PIN_SET, "release_B"))) return rc;
    HAL_Delay(RESET_MS);

    /* Keep the original B health-first sequence and stop at the first failed call. */
    if ((rc = health("initial_ERROR_STATUS", "initial_ERROR_CODE")) ||
        (rc = identity("initial_model", "initial_com_config", 0, 0))) return rc;

    uint8_t fsm = 0;
    begin("initial_SYSTEM_FSM");
    int read_rc = vl53l9_read8(&sensor, VL53L9_REGADDR_SYSTEM_FSM, &fsm);
    rc = finish(read_rc ? read_rc : fsm == 1U ? 0 : VL53L9_ERROR_INVALID_STATE,
                read_rc == 0, fsm, 0);
    if (rc || key == 'i') return rc;

    begin("program_volatile");
    rc = finish(vl53l9_set_com_config(&sensor, MOVED_ADDRESS, SENSOR_INSTANCE), 0, 0, 0);
    if (rc) return rc;
    sensor.address = MOVED_ADDRESS;
    if ((rc = identity("moved_model", "moved_com_config", MOVED_ADDRESS, SENSOR_INSTANCE)) ||
        (rc = probe_absent("default_address_absent", VL53L9_DEFAULT_7BIT_ADDRESS)) ||
        (rc = health("moved_ERROR_STATUS", "moved_ERROR_CODE")) || key == 'v') return rc;

    rc = identity("pre_daa_model", "pre_daa_com_config", MOVED_ADDRESS, SENSOR_INSTANCE);
    if (rc) return rc;
    sensor.bus_property &= ~PLATFORM_BUS_PROPERTY_I3C_LEGACY;
    return assign_dynamic();
}

static void print_snapshot(const char *point, const snapshot_t *s)
{
    printf("[I3C2 %s] t_ms=%" PRIu32 " State=0x%" PRIX32 " ErrorCode=0x%" PRIX32
           " I3C2->EVR=0x%08" PRIX32 " I3C2->SER=0x%08" PRIX32
           " I3C2->CFGR=0x%08" PRIX32 " I3C2->IER=0x%08" PRIX32
           " I3C2->TIMINGR0=0x%08" PRIX32 " I3C2->TIMINGR1=0x%08" PRIX32
           " GPIOH->IDR=0x%04" PRIX32 " GPIOD->IDR=0x%04" PRIX32
           " TxXferCount=%" PRIu32 " RxXferCount=%" PRIu32 "\n",
           point, s->ms, s->state, s->error, s->EVR, s->SER, s->CFGR, s->IER,
           s->TIMINGR0, s->TIMINGR1, s->GPIOH_IDR, s->GPIOD_IDR, s->tx_left, s->rx_left);
}

static void print_result(uint8_t key, int rc, bool held)
{
    for (unsigned i = 0; i < steps_used; ++i) {
        const step_t *step = &steps[i];
        printf("[I3C2 STEP] bus=I3C2 op=%s rc=%d hal_rc=%d t_ms=%" PRIu32
               " State=0x%" PRIX32 " ErrorCode=0x%" PRIX32,
               step->op, step->rc, step->hal_rc, step->ms, step->state, step->error);
        if (step->expected_nack) printf(" expected_nack=1");
        if (step->value_count >= 1U) printf(" value=0x%" PRIX32, step->value);
        if (step->value_count >= 2U) printf(" second=0x%" PRIX32, step->second);
        putchar('\n');
    }
    if (rc) {
        const frame_t *frame = &trace.frame;
        printf("[I3C2 FAIL] mode=%c bus=I3C2 op=%s rc=%d leg=%s addr=0x%02X count=%" PRIu32,
               key, trace.step.op, rc, frame->leg ? frame->leg : "none", frame->address,
               frame->count);
        if (frame->ccc) printf(" ccc=0x%02X", frame->ccc);
        if (frame->reg_valid) printf(" reg=0x%04X", frame->reg);
        if (frame->control_valid) printf(" CR_word=0x%08" PRIX32, frame->control);
        printf(" both_xshut_low=%u\n", (unsigned)held);
        print_snapshot("PRE", &trace.pre);
        if (trace.first_valid) print_snapshot("FIRST_BEFORE_CLEAR", &trace.first);
        print_snapshot("HAL_RETURN", &trace.post);
    } else if (held) {
        printf("[I3C2 PASS] mode=%c bus=I3C2 both_xshut_low=1\n", key);
    } else {
        printf("[I3C2 FAIL] mode=%c bus=I3C2 op=containment both_xshut_low=0\n", key);
    }
    if (daa_payload) {
        printf("[I3C2 DAA] payload_raw=0x%08" PRIX32 "%08" PRIX32 "\n",
               (uint32_t)(daa_payload >> 32), (uint32_t)daa_payload);
    }
}

void i3c2_diag_gpio_init(void)
{
    __HAL_RCC_GPIOD_CLK_ENABLE();
    HAL_GPIO_WritePin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOD, SENSOR_B_XSHUT, GPIO_PIN_RESET);
    GPIO_InitTypeDef gpio = {
        .Pin = XSHUT_ARD_Pin, .Mode = GPIO_MODE_OUTPUT_PP, .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_VERY_HIGH,
    };
    HAL_GPIO_Init(XSHUT_ARD_GPIO_Port, &gpio);
    gpio.Pin = SENSOR_B_XSHUT;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOD, &gpio);
    HAL_GPIO_ConfigPinAttributes(GPIOD, gpio.Pin | XSHUT_ARD_Pin, GPIO_PIN_SEC | GPIO_PIN_NPRIV);
}

void i3c2_diag_pin_attributes(void)
{
    HAL_GPIO_ConfigPinAttributes(GPIOH, GPIO_PIN_7 | GPIO_PIN_8, GPIO_PIN_SEC | GPIO_PIN_NPRIV);
    HAL_GPIO_ConfigPinAttributes(AP_CLK_GPIO_Port, AP_CLK_Pin, GPIO_PIN_SEC | GPIO_PIN_NPRIV);
    HAL_GPIO_ConfigPinAttributes(GPIOE, VCP_TX_Pin | VCP_RX_Pin, GPIO_PIN_SEC | GPIO_PIN_NPRIV);
}

void SysTick_Handler(void)
{
    HAL_IncTick();
}

_Noreturn void i3c2_diag_run(void)
{
    printf("[I3C2 BOOT] PCLK1_Hz=%" PRIu32 " I3C2_kernel_Hz=%" PRIu32
           " RCC->CCIPR4=0x%08" PRIX32 " RCC->APB1ENR1=0x%08" PRIX32
           " RCC->APB1RSTR1=0x%08" PRIX32 " RCC->RSR=0x%08" PRIX32
           " PWR->SVMCR1=0x%08" PRIX32 " PWR->SVMCR3=0x%08" PRIX32 "\n",
           HAL_RCC_GetPCLK1Freq(), HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_I3C2),
           RCC->CCIPR4, RCC->APB1ENR1, RCC->APB1RSTR1, RCC->RSR, PWR->SVMCR1, PWR->SVMCR3);
    printf("[I3C2 PINS] GPIOH->MODER=0x%08" PRIX32 " GPIOH->OTYPER=0x%08" PRIX32
           " GPIOH->OSPEEDR=0x%08" PRIX32 " GPIOH->PUPDR=0x%08" PRIX32
           " GPIOH->AFR[0]=0x%08" PRIX32 " GPIOH->AFR[1]=0x%08" PRIX32
           " GPIOH->SECCFGR=0x%08" PRIX32 " GPIOH->PRIVCFGR=0x%08" PRIX32
           " TIM14->PSC=%" PRIu32 " TIM14->ARR=%" PRIu32 " TIM14->CCR1=%" PRIu32 "\n",
           GPIOH->MODER, GPIOH->OTYPER, GPIOH->OSPEEDR, GPIOH->PUPDR, GPIOH->AFR[0],
           GPIOH->AFR[1], GPIOH->SECCFGR, GPIOH->PRIVCFGR, TIM14->PSC, TIM14->ARR, TIM14->CCR1);
    uint32_t kernel_hz = HAL_RCCEx_GetTIMGFreq();
    uint32_t psc = TIM14->PSC;
    uint32_t arr = TIM14->ARR;
    uint32_t ccr1 = TIM14->CCR1;
    uint32_t ap_clk_hz = kernel_hz / (psc + 1U) / (arr + 1U);
    printf("[AP_CLK] TIM14_kernel_hz=%" PRIu32 " PSC=%" PRIu32 " ARR=%" PRIu32
           " CCR1=%" PRIu32 " calculated_hz=%" PRIu32 " sensor_ext_clock_hz=%" PRIu32 "\n",
           kernel_hz, psc, arr, ccr1, ap_clk_hz, sensor.ext_clock);
    started_ms = HAL_GetTick();
    snapshot_t initial = sample(I3C2->EVR);
    print_snapshot("IDLE", &initial);

    puts("[I3C2 DIAG] i=identity+health v=volatile+readback d=DAA. One command per reset.");
    for (;;) {
        uint8_t key;
        if (HAL_UART_Receive(&hlpuart1, &key, 1, 100U) != HAL_OK ||
            (key != 'i' && key != 'v' && key != 'd')) continue;
        started_ms = HAL_GetTick();
        int rc = run(key);
        HAL_GPIO_WritePin(GPIOD, SENSOR_B_XSHUT | XSHUT_ARD_Pin, GPIO_PIN_RESET);
        uint32_t hold_started = HAL_GetTick();
        bool held;
        do {
            held = (GPIOD->IDR & (SENSOR_B_XSHUT | XSHUT_ARD_Pin)) == 0U;
        } while (!held && (uint32_t)(HAL_GetTick() - hold_started) < 2U);
        print_result(key, rc, held);
        for (;;) __WFI();
    }
}
