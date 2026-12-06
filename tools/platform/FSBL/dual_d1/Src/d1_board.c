#include "d1.h"
#include "d1_bus_trace.h"

#include "main.h"
#include "vl53l9_device_conf.h"

#include <stdio.h>

extern I3C_HandleTypeDef hi3c1;
#ifdef D1_DUAL_I3C
extern I3C_HandleTypeDef hi3c2;
#endif
extern UART_HandleTypeDef hlpuart1;

_Static_assert(NB_DEVICES == D1_COUNT, "D1 requires two sensor descriptors");

static vl53l9_device_t devices[NB_DEVICES] = {
    [D1_SENSOR_A] = {
        .bus = &hi3c1, .bus_type = PLATFORM_BUS_I3C,
        .address = VL53L9_DEFAULT_7BIT_ADDRESS,
        .vdda = VDDA_2V8, .vddio = VDDIO_1V8, .ext_clock = 12500000U,
        .xshut = { .pin = XSHUT_ARD_Pin, .port = XSHUT_ARD_GPIO_Port },
        .intr = { .pin = INTR_ARD_Pin, .port = INTR_ARD_GPIO_Port },
    },
    [D1_SENSOR_B] = {
#ifdef D1_DUAL_I3C
        .bus = &hi3c2,
#else
        .bus = &hi3c1,
#endif
        .bus_type = PLATFORM_BUS_I3C,
        .address = VL53L9_DEFAULT_7BIT_ADDRESS,
        .vdda = VDDA_2V8, .vddio = VDDIO_1V8, .ext_clock = 12500000U,
        .xshut = { .pin = GPIO_PIN_0, .port = GPIOD },
        .intr = { .pin = GPIO_PIN_0, .port = GPIOE },
    },
};

static const IRQn_Type exti_irq[NB_DEVICES] = {EXTI9_IRQn, EXTI0_IRQn};
static struct {
    uint8_t id, address;
    HAL_StatusTypeDef rc;
    uint32_t error;
    bool recorded;
} probe_failure;

typedef struct {
    uint32_t ms, cr1, ccer, psc, arr, compare, cnt_first, cnt_last;
    uint32_t pg2_mode, pg2_af, pg2_type, pg2_speed, pg2_pull, pd_odr, pd_idr;
    unsigned sda, scl;
#ifdef D1_DUAL_I3C
    unsigned sda2, scl2;
#endif
    bool sampled;
} board_sample_t;

static board_sample_t startup, after_release[D1_COUNT];

static void sample_board(board_sample_t *s) {
    s->ms = HAL_GetTick();
    s->cnt_first = TIM14->CNT;
    s->cr1 = TIM14->CR1;
    s->ccer = TIM14->CCER;
    s->psc = TIM14->PSC;
    s->arr = TIM14->ARR;
    s->compare = TIM14->CCR1;
    s->pg2_mode = (GPIOG->MODER >> 4) & 3U;
    s->pg2_af = (GPIOG->AFR[0] >> 8) & 15U;
    s->pg2_type = (GPIOG->OTYPER >> 2) & 1U;
    s->pg2_speed = (GPIOG->OSPEEDR >> 4) & 3U;
    s->pg2_pull = (GPIOG->PUPDR >> 4) & 3U;
    s->pd_odr = GPIOD->ODR;
    s->pd_idr = GPIOD->IDR;
    s->sda = (GPIOC->IDR & GPIO_PIN_1) != 0U;
    s->scl = (GPIOH->IDR & GPIO_PIN_9) != 0U;
#ifdef D1_DUAL_I3C
    s->sda2 = (GPIOH->IDR & GPIO_PIN_8) != 0U;
    s->scl2 = (GPIOH->IDR & GPIO_PIN_7) != 0U;
#endif
    s->cnt_last = TIM14->CNT;
    s->sampled = true;
}

static void print_board(const char *point, const board_sample_t *s) {
    if (!s->sampled) return;
    printf("[D1 PADS] point=%s uptime_ms=%lu tim14_cr1=0x%lx ccer=0x%lx psc=%lu arr=%lu "
           "ccr1=%lu cnt=%lu,%lu pg2=%lu,%lu,%lu,%lu,%lu "
           "pd_odr=0x%lx pd_idr=0x%lx sda=%u scl=%u",
           point, (unsigned long)s->ms, (unsigned long)s->cr1, (unsigned long)s->ccer,
           (unsigned long)s->psc, (unsigned long)s->arr, (unsigned long)s->compare,
           (unsigned long)s->cnt_first, (unsigned long)s->cnt_last, (unsigned long)s->pg2_mode,
           (unsigned long)s->pg2_af, (unsigned long)s->pg2_type, (unsigned long)s->pg2_speed,
           (unsigned long)s->pg2_pull, (unsigned long)s->pd_odr, (unsigned long)s->pd_idr, s->sda, s->scl);
#ifdef D1_DUAL_I3C
    printf(" i3c2_sda=%u i3c2_scl=%u", s->sda2, s->scl2);
#endif
    putchar('\n');
}

vl53l9_device_t *vl53l9_get_device(uint8_t id) {
    return id < NB_DEVICES ? &devices[id] : NULL;
}

void d1_gpio_init(void) {
    const platform_gpio_t *xshut = &devices[D1_SENSOR_B].xshut;
    const platform_gpio_t *intr = &devices[D1_SENSOR_B].intr;

    HAL_GPIO_WritePin(xshut->port, xshut->pin, GPIO_PIN_RESET);
    GPIO_InitTypeDef gpio = {
        .Pin = xshut->pin, .Mode = GPIO_MODE_OUTPUT_PP, .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_LOW,
    };
    HAL_GPIO_Init(xshut->port, &gpio);
    HAL_GPIO_ConfigPinAttributes(xshut->port, xshut->pin, GPIO_PIN_SEC | GPIO_PIN_NPRIV);

    HAL_GPIO_ConfigPinAttributes(intr->port, intr->pin, GPIO_PIN_SEC | GPIO_PIN_NPRIV);
    HAL_EXTI_ConfigLineAttributes(EXTI_LINE_0, EXTI_LINE_SEC);
    gpio = (GPIO_InitTypeDef){.Pin = intr->pin, .Mode = GPIO_MODE_IT_FALLING, .Pull = GPIO_NOPULL};
    HAL_GPIO_Init(intr->port, &gpio);
    NVIC_ClearTargetState(EXTI0_IRQn);
    HAL_NVIC_SetPriority(EXTI0_IRQn, 0, 0);
    /* Enable each EXTI vector only when its physically connected sensor is selected. */
}

int d1_set_xshut(uint8_t id, bool released) {
    vl53l9_device_t *dev = vl53l9_get_device(id);
    if (!dev) return VL53L9_ERROR_INVALID_PARAM;
    HAL_NVIC_DisableIRQ(exti_irq[id]);
    __HAL_GPIO_EXTI_CLEAR_FALLING_IT(dev->intr.pin);
    HAL_NVIC_ClearPendingIRQ(exti_irq[id]);
    if (released) HAL_NVIC_EnableIRQ(exti_irq[id]);

    GPIO_PinState level = released ? GPIO_PIN_SET : GPIO_PIN_RESET;
    HAL_GPIO_WritePin(dev->xshut.port, dev->xshut.pin, level);
    /* Bound the host pad check. The later sensor read verifies its response. */
    uint32_t started = HAL_GetTick();
    do {
        if (HAL_GPIO_ReadPin(dev->xshut.port, dev->xshut.pin) == level) {
            if (released) sample_board(&after_release[id]);
            return 0;
        }
    } while ((uint32_t)(HAL_GetTick() - started) < 2U);
    if (released) sample_board(&after_release[id]);
    return VL53L9_ERROR_INVALID_STATE;
}

void EXTI0_IRQHandler(void) {
    HAL_GPIO_EXTI_IRQHandler(devices[D1_SENSOR_B].intr.pin);
}

int d1_legacy_address_absent(uint8_t id, uint8_t address) {
    /* Use the HAL polling Tx path to preserve the real I3C SER error. The
     * convenience IsDeviceI2C_Ready API collapses ERRF to ADDRESS_NACK. */
    uint8_t unused = 0;
    uint32_t control = 0, status_word = 0;
    I3C_PrivateTypeDef private = {address, {&unused, 0}, {NULL, 0}, HAL_I3C_DIRECTION_WRITE};
    I3C_XferTypeDef xfer = {{&control, 1}, {&status_word, 1}, {&unused, 0}, {NULL, 0}};
    I3C_HandleTypeDef *bus = devices[id].bus;
    HAL_StatusTypeDef rc = HAL_I3C_AddDescToFrame(bus, NULL, &private, &xfer, 1,
                                                 I2C_PRIVATE_WITHOUT_ARB_STOP);
    if (rc != HAL_OK) return VL53L9_ERROR_INVALID_OPERATION;

    rc = HAL_I3C_Ctrl_Transmit(bus, &xfer, 100);
    if (rc == HAL_ERROR && bus->ErrorCode == HAL_I3C_ERROR_ADDRESS_NACK &&
        bus->State == HAL_I3C_STATE_READY) return 0;

    probe_failure.id = id;
    probe_failure.address = address;
    probe_failure.rc = rc;
    probe_failure.error = bus->ErrorCode;
    probe_failure.recorded = true;
    return rc == HAL_OK ? VL53L9_ERROR_INVALID_STATE : VL53L9_ERROR_INVALID_OPERATION;
}

void d1_app(void) {
    sample_board(&startup);
    /* The boot ROM can consume reset flags before application entry. */
    uint32_t rsr = RCC->RSR;
    printf("[D1 RESET] uptime_ms=%lu rcc_rsr=0x%08lx pin=%u por=%u bor=%u sw=%u "
           "iwdg=%u wwdg=%u lockup=%u low_power=%u\n",
           (unsigned long)HAL_GetTick(), (unsigned long)rsr,
           (unsigned)((rsr & RCC_RSR_PINRSTF) != 0), (unsigned)((rsr & RCC_RSR_PORRSTF) != 0),
           (unsigned)((rsr & RCC_RSR_BORRSTF) != 0), (unsigned)((rsr & RCC_RSR_SFTRSTF) != 0),
           (unsigned)((rsr & RCC_RSR_IWDGRSTF) != 0), (unsigned)((rsr & RCC_RSR_WWDGRSTF) != 0),
           (unsigned)((rsr & RCC_RSR_LCKRSTF) != 0), (unsigned)((rsr & RCC_RSR_LPWRRSTF) != 0));
#ifdef D1_DUAL_I3C
    puts("[D1 DUAL-I3C] Both XSHUT low. Send a (A on I3C1), b (B on I3C2), or d (both). One test per reset.");
#else
    printf("[D1] both XSHUT low. Send a (A health-first), A (A identity-first), "
           "n (A identity-first, skip pre-release probes, physical A only), b (B), or d (both). One test per reset.\n");
#endif
    for (;;) {
        uint8_t key;
        if (HAL_UART_Receive(&hlpuart1, &key, 1, 100U) != HAL_OK) continue;
        uint8_t selected;
        d1_start_mode_t mode = D1_START_HEALTH_FIRST;
        switch (key) {
            case 'a': selected = D1_MASK_A; break;
#ifndef D1_DUAL_I3C
            case 'A': selected = D1_MASK_A; mode = D1_START_IDENTITY_FIRST; break;
            case 'n': selected = D1_MASK_A; mode = D1_START_IDENTITY_NO_PREPROBES; break;
#endif
            case 'b': selected = D1_MASK_B; break;
            case 'd': selected = D1_MASK_BOTH; break;
            default: continue;
        }
        d1_bus_trace_begin();
        d1_bring_up(selected, mode);
        d1_bus_trace_dump();
        print_board("startup", &startup);
        print_board("release_A", &after_release[D1_SENSOR_A]);
        print_board("release_B", &after_release[D1_SENSOR_B]);
        if (probe_failure.recorded) {
            printf("[D1 PROBE] address=0x%02x hal=%d error=0x%lx id=%c bus=I3C%u\n",
                   (unsigned)probe_failure.address, (int)probe_failure.rc, (unsigned long)probe_failure.error,
                   'A' + probe_failure.id, devices[probe_failure.id].bus == &hi3c1 ? 1U : 2U);
        }
        /* Standby on success and both XSHUT low on failure. Keep state for SWD inspection. */
        for (;;) __WFI();
    }
}
