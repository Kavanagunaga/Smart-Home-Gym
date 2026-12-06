#include "dual_ranging.h"

#ifdef CN2_LDD_DIAG
#include "dual_cn2_ldd_diag.h"
#endif

#include "main.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"
#include "vl53l9_utils.h"
#ifdef DUAL_I3C2_CN2
#include "dual_cn2.h"
#endif

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define FRAME_READY_TIMEOUT_MS 1000U
#define RELEASE_GUARD_US 1000U
#define RELEASE_TIMEOUT_MS 30U

_Static_assert(NB_DEVICES == 2U && DUAL_CAMERA == 0 && DUAL_ARDUINO == 1, "Factory descriptor order");
_Static_assert(sizeof(vl53l9_meta_t) == VL53L9_STATUS_SIZE, "I3C status trailer layout");

static const char *const sensor_names[] = {"B", "A"};
static const char *const bus_names[] = {"I3C2", "I3C1"};
static const IRQn_Type frame_irqs[] = {INTR_CAM_EXTI_IRQn, INTR_ARD_EXTI_IRQn};

typedef struct {
    volatile uint32_t generation;
    uint32_t baseline;
    uint32_t last_trigger;
    uint32_t last_release;
    bool triggered;
    bool in_flight;
    bool captured;
    uint32_t captured_frame;
    uint32_t processed_frame;
    uint32_t processed_count;
    uint32_t reported_count;
    float center_mm;
} sensor_state_t;

static sensor_state_t sensors[NB_DEVICES];
static uint32_t stream_started_ms, report_ms;
static TIM_HandleTypeDef camera_timer;

void dual_require(uint8_t id, const char *stage, int rc)
{
    if (rc == 0) return;
    const vl53l9_device_t *dev = id < NB_DEVICES ? vl53l9_get_device(id) : NULL;
    if (dev && dev->bus) {
        const I3C_HandleTypeDef *bus = dev->bus;
        /* Snapshot before XSHUT or any additional sensor transaction. */
        uint32_t state = bus->State, error = bus->ErrorCode;
        uint32_t ser = bus->Instance->SER, evr = bus->Instance->EVR;
        uint32_t dma_ctrl = bus->hdmacr ? bus->hdmacr->ErrorCode : 0U;
        uint32_t dma_rx = bus->hdmarx ? bus->hdmarx->ErrorCode : 0U;
        uint32_t irq = sensors[id].generation;
        unsigned pin = (unsigned)HAL_GPIO_ReadPin(dev->intr.port, dev->intr.pin);
        printf("[DUAL FAIL] id=%u sensor=%s bus=%s stage=%s rc=%d state=0x%" PRIX32
               " i3c=0x%" PRIX32 " SER=0x%" PRIX32 " EVR=0x%" PRIX32
               " dma_ctrl=0x%" PRIX32 " dma_rx=0x%" PRIX32 " irq=%" PRIu32
               " baseline=%" PRIu32 " intr=%u last_processed_frame=%" PRIu32 "\n",
               id, sensor_names[id], bus_names[id], stage, rc, state, error, ser, evr,
               dma_ctrl, dma_rx, irq, sensors[id].baseline, pin, sensors[id].processed_frame);
    } else {
        printf("[DUAL FAIL] stage=%s rc=%d\n", stage, rc);
    }
#ifdef CN2_LDD_DIAG
    dual_ldd_report();
#endif
#ifdef DUAL_I3C2_CN2
    dual_daa_report();
#endif
    HAL_GPIO_WritePin(XSHUT_CAM_GPIO_Port, XSHUT_CAM_Pin, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(XSHUT_ARD_GPIO_Port, XSHUT_ARD_Pin, GPIO_PIN_RESET);
    for (;;) __WFI();
}

void dual_start_camera_clock(void)
{
    uint32_t timer_hz = HAL_RCCEx_GetTIMGFreq();
    dual_require(DUAL_BOARD, "timer_kernel", timer_hz == 200000000U ? 0 : VL53L9_ERROR_INVALID_STATE);
#ifdef DUAL_I3C2_CN2
    /* Independent AP_CLK on Arduino D10. */
    const uint32_t divider = timer_hz / CN2_AP_CLK_HZ;
    __HAL_RCC_TIM16_CLK_ENABLE();
    __HAL_RCC_TIM16_FORCE_RESET();
    __HAL_RCC_TIM16_RELEASE_RESET();
    camera_timer.Instance = TIM16;
    const uint32_t clock_pin = GPIO_PIN_3;
    const uint32_t clock_af = GPIO_AF1_TIM16;
#else
    const uint32_t divider = 16U;
    __HAL_RCC_TIM2_CLK_ENABLE();
    __HAL_RCC_TIM2_FORCE_RESET();
    __HAL_RCC_TIM2_RELEASE_RESET();
    camera_timer.Instance = TIM2;
    const uint32_t clock_pin = GPIO_PIN_0;
    const uint32_t clock_af = GPIO_AF1_TIM2;
#endif
    camera_timer.Init.Prescaler = 0U;
    camera_timer.Init.CounterMode = TIM_COUNTERMODE_UP;
    camera_timer.Init.Period = divider - 1U;
    camera_timer.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    camera_timer.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    dual_require(DUAL_CAMERA, "camera_pwm_init", HAL_TIM_PWM_Init(&camera_timer));
    const TIM_OC_InitTypeDef pwm = {
        .OCMode = TIM_OCMODE_PWM1, .Pulse = divider / 2U, .OCPolarity = TIM_OCPOLARITY_HIGH,
        .OCFastMode = TIM_OCFAST_ENABLE,
    };
    dual_require(DUAL_CAMERA, "camera_pwm_channel",
                 HAL_TIM_PWM_ConfigChannel(&camera_timer, &pwm, TIM_CHANNEL_1));

    __HAL_RCC_GPIOA_CLK_ENABLE();
    HAL_GPIO_ConfigPinAttributes(GPIOA, clock_pin, GPIO_PIN_SEC | GPIO_PIN_NPRIV);
    GPIO_InitTypeDef gpio = {
        .Pin = clock_pin, .Mode = GPIO_MODE_AF_PP, .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_VERY_HIGH, .Alternate = clock_af,
    };
    HAL_GPIO_Init(GPIOA, &gpio);
    dual_require(DUAL_CAMERA, "camera_pwm_start", HAL_TIM_PWM_Start(&camera_timer, TIM_CHANNEL_1));
#ifdef DUAL_I3C2_CN2
    printf("[DUAL CLOCK] timer_hz=%" PRIu32 " B_PA3_hz=%" PRIu32 " A_PG2_hz=%" PRIu32 "\n",
           timer_hz, timer_hz / (TIM16->PSC + 1U) / (TIM16->ARR + 1U),
           timer_hz / (TIM14->PSC + 1U) / (TIM14->ARR + 1U));
#else
    printf("[DUAL CLOCK] timer_hz=%" PRIu32 " B_PA0_hz=%" PRIu32 " A_PG2_hz=%" PRIu32 "\n",
           timer_hz, timer_hz / (TIM2->PSC + 1U) / (TIM2->ARR + 1U),
           timer_hz / (TIM14->PSC + 1U) / (TIM14->ARR + 1U));
#endif
}

void dual_log_ready(uint8_t id)
{
    const vl53l9_device_t *dev = vl53l9_get_device(id);
    printf("[DUAL READY] id=%u sensor=%s bus=%s addr=0x%02X calibration_bytes=%u\n",
           id, sensor_names[id], bus_names[id], dev->address, (unsigned)VL53L9_CALIB_DATA_SIZE);
}

void dual_begin_stream(void)
{
    dual_require(DUAL_BOARD, "profiler", platform_profiler_enable());
    stream_started_ms = HAL_GetTick();
    report_ms = stream_started_ms;
}

void dual_frame_irq(uint16_t pin)
{
    if (pin == INTR_CAM_Pin) ++sensors[DUAL_CAMERA].generation;
    if (pin == INTR_ARD_Pin) ++sensors[DUAL_ARDUINO].generation;
}

void dual_trigger(uint8_t id, uint32_t period_us)
{
    vl53l9_device_t *dev = vl53l9_get_device(id);
    sensor_state_t *s = &sensors[id];
    dual_require(id, "frame_not_retired", s->in_flight ? VL53L9_ERROR_INVALID_STATE : 0);
    if (s->triggered) {
        uint32_t started = HAL_GetTick();
        for (;;) {
            uint32_t now = platform_profiler_get_timestamp();
            if (platform_profiler_convert_to_us(now - s->last_trigger) >= period_us &&
                platform_profiler_convert_to_us(now - s->last_release) >= RELEASE_GUARD_US) break;
            if ((uint32_t)(HAL_GetTick() - started) >= (period_us + 999U) / 1000U + 10U) {
                dual_require(id, "trigger_deadline", VL53L9_ERROR_TIMEOUT);
            }
        }
    }

    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    bool inactive = true;
#ifdef CN2_POLL_FRAME_READY
    if (id != DUAL_CAMERA)
#endif
    {
        inactive = HAL_GPIO_ReadPin(dev->intr.port, dev->intr.pin) == GPIO_PIN_SET;
        if (inactive) {
            __HAL_GPIO_EXTI_CLEAR_FALLING_IT(dev->intr.pin);
            __DSB();
            HAL_NVIC_ClearPendingIRQ(frame_irqs[id]);
            __DSB();
            inactive = HAL_GPIO_ReadPin(dev->intr.port, dev->intr.pin) == GPIO_PIN_SET &&
                       !__HAL_GPIO_EXTI_GET_FALLING_IT(dev->intr.pin);
        }
    }
    s->baseline = s->generation;
    __set_PRIMASK(primask);
    dual_require(id, "arm_frame_ready", inactive ? 0 : VL53L9_ERROR_INVALID_STATE);
#ifdef CN2_LDD_DIAG
    dual_ldd_boundary(id, "before_trigger", 0);
    int trigger_rc = vl53l9_trigger_frame(dev);
    dual_ldd_boundary(id, "after_trigger", trigger_rc);
    dual_require(id, "trigger_frame", trigger_rc);
#else
    dual_require(id, "trigger_frame", vl53l9_trigger_frame(dev));
#endif
    s->last_trigger = platform_profiler_get_timestamp();
    s->triggered = true;
    s->in_flight = true;
}

void dual_wait_frame_ready(uint8_t id)
{
#ifdef CN2_POLL_FRAME_READY
    if (id == DUAL_CAMERA) return;
#endif
#ifdef CN2_LDD_DIAG
    dual_ldd_boundary(id, "before_ready", 0);
#endif
    const sensor_state_t *s = &sensors[id];
    uint32_t started = HAL_GetTick();
    while (s->generation == s->baseline &&
           (uint32_t)(HAL_GetTick() - started) < FRAME_READY_TIMEOUT_MS) {
    }
    int rc = s->generation == s->baseline ? VL53L9_ERROR_TIMEOUT : 0;
#ifdef CN2_LDD_DIAG
    dual_ldd_boundary(id, "after_ready", rc);
#endif
    dual_require(id, "frame_ready_irq", rc);
}

void dual_retire_frame(uint8_t id, const uint8_t *raw, uint16_t size,
                       uint16_t width, uint16_t height, uint8_t binning, uint8_t dss)
{
    vl53l9_device_t *dev = vl53l9_get_device(id);
    sensor_state_t *s = &sensors[id];
    uint32_t started = HAL_GetTick();
    for (;;) {
        uint8_t ready = 0;
        dual_require(id, "frame_ready_after_ack_read", vl53l9_poll_frame(dev, &ready));
        if (!ready) {
#ifdef CN2_POLL_FRAME_READY
            if (id == DUAL_CAMERA) break;
#endif
            if (HAL_GPIO_ReadPin(dev->intr.port, dev->intr.pin) == GPIO_PIN_SET) break;
        }
        if ((uint32_t)(HAL_GetTick() - started) >= RELEASE_TIMEOUT_MS)
            dual_require(id, "frame_ready_release", VL53L9_ERROR_TIMEOUT);
        HAL_Delay(1);
    }
    s->last_release = platform_profiler_get_timestamp();
    s->in_flight = false;

    uint8_t command_error = 0;
    dual_require(id, "read_ack_command_error", vl53l9_read8(dev, VL53L9_REGADDR_COMMAND_ERROR, &command_error));
    dual_require(id, "ack_command_error", command_error ? VL53L9_ERROR_INVALID_STATE : 0);

    /* The installed I3C parser locates the status trailer at this same offset. */
    vl53l9_meta_t meta;
    dual_require(id, "raw_trailer_size", size >= sizeof meta ? 0 : VL53L9_ERROR_INVALID_PARAM);
    memcpy(&meta, raw + size - sizeof meta, sizeof meta);
    dual_require(id, "raw_trailer_geometry",
                 meta.frame_width == width && meta.frame_height == height &&
                 meta.binning == binning && meta.dss_mode == dss ? 0 : VL53L9_ERROR_INVALID_STATE);
    uint32_t delta = meta.frame_counter - s->captured_frame;
    dual_require(id, "raw_frame_counter", s->captured && (delta == 0U || delta > INT32_MAX) ?
                 VL53L9_ERROR_INVALID_STATE : 0);
    s->captured = true;
    s->captured_frame = meta.frame_counter;
#ifdef CN2_LDD_DIAG
    dual_ldd_boundary(id, "after_retire", 0);
    dual_ldd_verified(id, s->captured_frame);
#endif
}

void dual_record_processed(uint8_t id, const float *depth, uint16_t width, uint16_t height)
{
    sensor_state_t *s = &sensors[id];
    dual_require(id, "depth_buffer", depth ? 0 : VL53L9_ERROR_INVALID_STATE);
    s->center_mm = depth[(size_t)(height / 2U) * width + width / 2U];
    s->processed_frame = s->captured_frame;
    ++s->processed_count;
}

void dual_report_frames(void)
{
    uint32_t now = HAL_GetTick();
    uint32_t elapsed_ms = now - report_ms;
    if (elapsed_ms < 1000U) return;
    report_ms = now;

    for (uint8_t id = 0; id < NB_DEVICES; ++id) {
        sensor_state_t *s = &sensors[id];
        uint32_t count = s->processed_count - s->reported_count;
        s->reported_count = s->processed_count;
        char center[16] = "NA";
        if (s->processed_count && isfinite(s->center_mm) && s->center_mm > 0.0f && s->center_mm < 12000.0f) {
            uint32_t tenths = (uint32_t)(s->center_mm * 10.0f + 0.5f);
            snprintf(center, sizeof center, "%" PRIu32 ".%" PRIu32, tenths / 10U, tenths % 10U);
        }
        printf("[DUAL FRAME] t_ms=%" PRIu32 " interval_ms=%" PRIu32 " id=%u sensor=%s bus=%s"
               " frames=%" PRIu32 " new=%" PRIu32 " frame=%" PRIu32 " center_mm=%s\n",
               now - stream_started_ms, elapsed_ms, id, sensor_names[id], bus_names[id],
               s->processed_count, count, s->processed_frame, center);
    }
}
