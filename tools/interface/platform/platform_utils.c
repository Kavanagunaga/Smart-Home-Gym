/**
 ******************************************************************************
 * @file    platform_utils.c
 * @author  IMD Software Team
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2026 STMicroelectronics.
 * All rights reserved.
 *
 * This software is licensed under terms that can be found in the LICENSE file
 * in the root directory of this software component.
 * If no LICENSE file comes with this software, it is provided AS-IS.
 *
 ******************************************************************************
 */

// private includes
#include "stm32n6xx_hal.h"

#include "stm32n6xx_hal_i3c.h"
#include "vl53l9_device_conf.h"
#include "vl53l9_interface.h"
#include "vl53l9_platform.h"
#include "vl53l9_reg.h"

#include <stdio.h>
#include <string.h>

// when updating use semantic versioning (https://semver.org/)
#define FW_MAJOR (1)
#define FW_MINOR (1)
#define FW_PATCH (1)

typedef enum {
    I3C_SCL_FREQ_1MHZ,
    I3C_SCL_FREQ_12_5MHZ,
} i3c_scl_freq_t;

typedef enum {
    I3C_INSTANCE_1 = 0u,
    I3C_INSTANCE_2 = 1u,
    I3C_INSTANCE_MAX, // NOTE: keep this entry as the last one
} i3c_instance_t;

extern DCMIPP_HandleTypeDef hdcmipp;
extern I3C_HandleTypeDef hi3c1;
extern I3C_HandleTypeDef hi3c2;

static I3C_HandleTypeDef *g_i3c_handles[] = { &hi3c1, &hi3c2, NULL };
static uint8_t g_i3c_daa_count = 0;            // debug purpose, number of devices detected during I3C DAA procedure
static uint64_t g_i3c_daa_payload[NB_DEVICES]; // debug purpose, payloads of devices detected during I3C DAA procedure

static volatile bool g_i3c_dma_rx_evt[I3C_INSTANCE_MAX];
static volatile bool g_i3c_daa_evt[I3C_INSTANCE_MAX];
static volatile bool g_i3c_ibi_evt[NB_DEVICES];
static volatile bool g_irq_evt[NB_DEVICES];
static volatile bool g_cam_pipe_frame_evt;

typedef struct {
    uint32_t count, tick_ms, pin, attempt;
} pd9_irq_diag_t;

typedef struct {
    uint32_t count, tick_ms, pin, event, pending;
    uint32_t irq_tick_ms, irq_pin, irq_attempt;
} pd9_sample_t;

typedef struct {
    bool valid, device_known, read_attempted;
    const char *reason;
    const void *device;
    void *bus;
    uint32_t bus_type, driver_line;
    int read_rc;
    uint8_t raw;
    pd9_sample_t failure;
} frame_ready_diag_t;

/* Only the PD9 ISR writes this record; only the main loop writes attempt. */
static volatile pd9_irq_diag_t g_pd9_irq_diag;
static volatile uint32_t g_stream_diag_attempt;
static struct {
    bool armed;
    uint8_t id;
    uint32_t generation;
} g_pd9_frame;
static struct {
    bool active, wait_seen, arm_seen;
    uint8_t id;
    uint32_t last_captured_frame, last_processed_frame;
    uint32_t wait_timeout_ms;
    int wait_rc, arm_rc;
    pd9_sample_t trigger, wait_return, arm;
    frame_ready_diag_t ready;
} g_stream_diag;

static pd9_sample_t _stream_diag_sample(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    /* Copy the ISR's multiword record atomically; do not acknowledge any event. */
    pd9_sample_t sample = {
        .count = g_pd9_irq_diag.count,
        .tick_ms = HAL_GetTick(),
        .pin = (GPIOD->IDR & GPIO_PIN_9) != 0U,
        .event = g_stream_diag.id < NB_DEVICES ? g_irq_evt[g_stream_diag.id] : false,
        .pending = __HAL_GPIO_EXTI_GET_FALLING_IT(GPIO_PIN_9) != 0U,
        .irq_tick_ms = g_pd9_irq_diag.tick_ms,
        .irq_pin = g_pd9_irq_diag.pin,
        .irq_attempt = g_pd9_irq_diag.attempt,
    };
    __set_PRIMASK(primask);
    return sample;
}

void platform_stream_diag_begin(uint8_t id, uint32_t last_captured_frame, uint32_t last_processed_frame) {
    g_stream_diag.id = id;
    g_stream_diag.last_captured_frame = last_captured_frame;
    g_stream_diag.last_processed_frame = last_processed_frame;
    g_stream_diag.wait_seen = false;
    g_stream_diag.arm_seen = false;
    g_stream_diag.wait_timeout_ms = 0;
    g_stream_diag.ready.valid = false;
    g_stream_diag.active = true;
    ++g_stream_diag_attempt;
    /* Snapshot immediately before the application's trigger call. */
    g_stream_diag.trigger = _stream_diag_sample();
}

int platform_arm_frame_ready(uint8_t id) {
    vl53l9_device_t *device = vl53l9_get_device(id);
    int ret = VL53L9_ERROR_INVALID_PARAM;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    g_pd9_frame.armed = false;
    g_pd9_frame.id = id;
    g_pd9_frame.generation = g_pd9_irq_diag.count;
    if (device != NULL && device->intr.port == GPIOD && device->intr.pin == GPIO_PIN_9) {
        g_irq_evt[id] = false;
        ret = VL53L9_ERROR_INVALID_STATE;
        /* A still-active line belongs to the preceding acquisition: do not trigger again. */
        if ((GPIOD->IDR & GPIO_PIN_9) != 0U) {
            __HAL_GPIO_EXTI_CLEAR_FALLING_IT(GPIO_PIN_9);
            __DSB();
            HAL_NVIC_ClearPendingIRQ(EXTI9_IRQn);
            __DSB();
            /* Reject an edge arriving during cleanup rather than treating it as the new frame. */
            if ((GPIOD->IDR & GPIO_PIN_9) != 0U &&
                __HAL_GPIO_EXTI_GET_FALLING_IT(GPIO_PIN_9) == 0U) {
                g_pd9_frame.armed = true;
                ret = 0;
            }
        }
    }
    if (g_stream_diag.active && g_stream_diag.id == id) {
        g_stream_diag.arm = _stream_diag_sample();
        g_stream_diag.arm_rc = ret;
        g_stream_diag.arm_seen = true;
    }
    __set_PRIMASK(primask);
    return ret;
}

void platform_stream_diag_wait_return(int ret) {
    if (!g_stream_diag.wait_seen) {
        g_stream_diag.wait_return = _stream_diag_sample();
    }
    g_stream_diag.wait_rc = ret;
    g_stream_diag.wait_seen = true;
}

int platform_stream_diag_read_frame_ready(void *const p_dev, uint8_t *p_value, uint32_t driver_line) {
    if (!g_stream_diag.active) {
        return vl53l9_read8(p_dev, VL53L9_REGADDR_FRAME_READY, p_value);
    }

    frame_ready_diag_t diag = { .device = p_dev, .driver_line = driver_line,
                               .reason = "invalid_descriptor" };
    vl53l9_device_t *device = vl53l9_get_device(g_stream_diag.id);
    int ret = VL53L9_ERROR_INVALID_PARAM;
    /* Never dereference an unknown pointer, including NULL. */
    diag.device_known = p_dev != NULL && p_dev == device;
    if (diag.device_known) {
        diag.bus_type = (uint32_t)device->bus_type;
        diag.bus = device->bus;
        if ((device->bus_type & PLATFORM_BUS_I3C) == 0U) {
            diag.reason = "invalid_bus_type";
            ret = VL53L9_ERROR_INVALID_STATE;
        } else if ((device->bus == &hi3c1 || device->bus == &hi3c2) && p_value != NULL) {
            diag.read_attempted = true;
            *p_value = 0; /* invalid unless the register read succeeds */
            ret = vl53l9_read8(p_dev, VL53L9_REGADDR_FRAME_READY, p_value);
            diag.raw = *p_value;
            if (ret == 0 && (diag.raw & VL53L9_REGFIELD_FRAME_READY) != 0U) {
                return ret;
            }
            diag.reason = ret != 0 ? "read_failed" : "not_ready";
        }
    }
    diag.read_rc = ret;
    diag.failure = _stream_diag_sample();
    diag.valid = true;
    g_stream_diag.ready = diag; /* frozen before the caller prints or reads sensor status */
    return ret;
}

static void _stream_diag_print_sample(const char *checkpoint, const pd9_sample_t *sample) {
    printf("[PD9 DIAG] checkpoint=%s t_ms=%lu irq=%lu pin=%lu event=%lu pending=%lu\n",
           checkpoint, (unsigned long)sample->tick_ms, (unsigned long)sample->count,
           (unsigned long)sample->pin, (unsigned long)sample->event, (unsigned long)sample->pending);
}

void platform_stream_diag_dump(void) {
    if (!g_stream_diag.active) {
        return;
    }
    /* Freeze the live IRQ information before any console output. */
    pd9_sample_t failure = g_stream_diag.ready.valid ? g_stream_diag.ready.failure : _stream_diag_sample();
    if (g_stream_diag.ready.valid) {
        const frame_ready_diag_t *diag = &g_stream_diag.ready;
        char read_rc[12] = "NA";
        if (diag->read_attempted) {
            snprintf(read_rc, sizeof(read_rc), "%d", diag->read_rc);
        }
        printf("[READY DIAG] reason=%s reg=0x%04X driver_line=%lu read_attempted=%u read_rc=%s "
               "raw=0x%02X raw_valid=%u dev=%p device_known=%u bus=%p bus_type=0x%lX bus_type_valid=%u\n",
               diag->reason, (unsigned int)VL53L9_REGADDR_FRAME_READY, (unsigned long)diag->driver_line,
               (unsigned int)diag->read_attempted, read_rc, (unsigned int)diag->raw,
               (unsigned int)(diag->read_attempted && diag->read_rc == 0), (void *)diag->device,
               (unsigned int)diag->device_known, diag->bus, (unsigned long)diag->bus_type,
               (unsigned int)diag->device_known);
    }
    printf("[PD9 DIAG] attempt=%lu last_captured=%lu last_processed_at_trigger=%lu wait_seen=%u wait_rc=%d\n",
           (unsigned long)g_stream_diag_attempt, (unsigned long)g_stream_diag.last_captured_frame,
           (unsigned long)g_stream_diag.last_processed_frame, (unsigned int)g_stream_diag.wait_seen,
           g_stream_diag.wait_seen ? g_stream_diag.wait_rc : 0);
    _stream_diag_print_sample("trigger_before_call", &g_stream_diag.trigger);
    if (g_stream_diag.arm_seen) {
        _stream_diag_print_sample("armed_before_trigger", &g_stream_diag.arm);
        printf("[PD9 DIAG] arm_rc=%d baseline_irq=%lu wait_irq_delta=%lu timeout_ms=%lu timed_out=%u\n",
               g_stream_diag.arm_rc, (unsigned long)g_pd9_frame.generation,
               (unsigned long)(g_stream_diag.wait_seen ?
                               g_stream_diag.wait_return.count - g_pd9_frame.generation : 0U),
               (unsigned long)g_stream_diag.wait_timeout_ms,
               (unsigned int)(g_stream_diag.wait_seen && g_stream_diag.wait_rc == -1));
    }
    if (g_stream_diag.wait_seen) {
        _stream_diag_print_sample("wait_return", &g_stream_diag.wait_return);
    }
    _stream_diag_print_sample("failure", &failure);
    printf("[PD9 DIAG] last_irq_valid=%u irq=%lu t_ms=%lu pin=%lu attempt=%lu\n",
           (unsigned int)(failure.count != 0U), (unsigned long)failure.count,
           (unsigned long)failure.irq_tick_ms, (unsigned long)failure.irq_pin,
           (unsigned long)failure.irq_attempt);
}

/* private functions prototypes */

static int _timeout_expire(uint32_t to_start, uint32_t to_value);
static int _get_i3c_instance(I3C_HandleTypeDef *p_hi3c);
static int _set_i3c_scl_freq(I3C_HandleTypeDef *p_hi3c, i3c_scl_freq_t freq);

/* exported functions */

int platform_delay(uint32_t delay_ms) {
    HAL_Delay(delay_ms);
    return 0;
}

int platform_get_version(platform_version_t *version) {

    version->interface = (_version_t){ .major = INTERFACE_MAJOR, .minor = INTERFACE_MINOR, .patch = INTERFACE_PATCH };
    version->firmware = (_version_t){ .major = FW_MAJOR, .minor = FW_MINOR, .patch = FW_PATCH };
    version->driver =
        (_version_t){ .major = VL53L9_CORE_MAJOR, .minor = VL53L9_CORE_MINOR, .patch = VL53L9_CORE_PATCH };

    strncpy(version->board_name, "nucleo-n657x0-q", BOARD_NAME_STR_SIZE);

    return 0;
}

/* device power management */

int platform_power_reset(uint8_t id) {
    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    HAL_GPIO_WritePin((GPIO_TypeDef *)p_dev->xshut.port, p_dev->xshut.pin, GPIO_PIN_RESET);
    HAL_Delay(50);
    HAL_GPIO_WritePin((GPIO_TypeDef *)p_dev->xshut.port, p_dev->xshut.pin, GPIO_PIN_SET);
    HAL_Delay(50);
    return 0;
}

int platform_power_enable(uint8_t id) {
    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    HAL_GPIO_WritePin((GPIO_TypeDef *)p_dev->xshut.port, p_dev->xshut.pin, GPIO_PIN_SET);
    HAL_Delay(50);
    return 0;
}

int platform_power_disable(uint8_t id) {
    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    HAL_GPIO_WritePin((GPIO_TypeDef *)p_dev->xshut.port, p_dev->xshut.pin, GPIO_PIN_RESET);
    HAL_Delay(50);
    return 0;
}

/* i2c/i3c interfaces */

// NOTE: in case of multiple devices, this method requires that instance id have been correctly set for each of them
// TODO: enable ibi notifications (up to 4 devices only)

int platform_assign_dynamic_address(void)
{
    g_i3c_daa_count = 0;

    for (int bus = 0; g_i3c_handles[bus] != NULL; bus++) {

        I3C_HandleTypeDef *p_hi3c = g_i3c_handles[bus];
        int expected = 0;

        /* Only process buses with configured devices */
        for (int d = 0; d < NB_DEVICES; d++) {
            vl53l9_device_t *dev = vl53l9_get_device(d);
            if (dev != NULL && dev->bus == p_hi3c) {
                expected++;
            }
        }

        if (expected == 0) {
            continue;
        }

        i3c_instance_t instance = _get_i3c_instance(p_hi3c);
        g_i3c_daa_evt[instance] = false;

        if (_set_i3c_scl_freq(p_hi3c, I3C_SCL_FREQ_1MHZ) != 0) {
            printf("[I3C ERROR] Failed to configure 1 MHz DAA timing\n");
            return -1;
        }

        HAL_StatusTypeDef status = HAL_OK;
        int completed = 0;

        for (unsigned attempt = 0;
             attempt < (unsigned)(NB_DEVICES + 3U);
             attempt++) {

            uint64_t payload = 0;

            status = HAL_I3C_Ctrl_DynAddrAssign(
                p_hi3c,
                &payload,
                I3C_RSTDAA_THEN_ENTDAA,
                5000
            );

            printf("[I3C] bus=%d status=%d error=0x%08lX\n",
                   bus, (int)status,
                   (unsigned long)p_hi3c->ErrorCode);

            if (status == HAL_OK) {
                completed = 1;
                break;
            }

            if (status != HAL_BUSY) {
                printf("[I3C ERROR] DAA failed\n");
                return -1;
            }


            I3C_ENTDAAPayloadTypeDef info = {0};

            HAL_StatusTypeDef info_status =
                HAL_I3C_Get_ENTDAA_Payload_Info(
                    p_hi3c,
                    payload,
                    &info
                );

            printf("[I3C] Payload decode status=%d\n",
                   (int)info_status);

            if (info_status != HAL_OK) {
                printf("[I3C ERROR] Failed to decode ENTDAA payload\n");
                return -1;
            }

            printf("[I3C] Detected MIPIID=%lu\n",
                   (unsigned long)info.PID.MIPIID);

            int matched = 0;

            for (int d = 0; d < NB_DEVICES; d++) {
                vl53l9_device_t *dev = vl53l9_get_device(d);

                if (dev == NULL ||
                    dev->bus != p_hi3c ||
                    info.PID.MIPIID != dev->instance_id) {
                    continue;
                }

                HAL_StatusTypeDef addr_status =
                    HAL_I3C_Ctrl_SetDynAddr(
                        p_hi3c, dev->address
                    );

                printf("[I3C] SetDynAddr status=%d\n",
                       (int)addr_status);

                if (addr_status != HAL_OK) {
                    printf("[I3C ERROR] Address assignment failed\n");
                    return -1;
                }

                if (g_i3c_daa_count >= NB_DEVICES) {
                    printf("[I3C ERROR] Device count overflow\n");
                    return -1;
                }

                HAL_Delay(1);

                g_i3c_daa_payload[g_i3c_daa_count++] = payload;
                matched = 1;
                break;
            }

            if (!matched) {
                printf("[I3C ERROR] Unexpected target PID\n");
                return -1;
            }
        }

        if (!completed) {
            printf("[I3C ERROR] DAA did not complete\n");
            return -1;
        }

        g_i3c_daa_evt[instance] = true;

        if (_set_i3c_scl_freq(p_hi3c, I3C_SCL_FREQ_12_5MHZ) != 0) {
            printf("[I3C ERROR] Failed to configure 12.5 MHz transfer timing\n");
            return -1;
        }
    }

    if (g_i3c_daa_count != NB_DEVICES) {
        printf("[I3C ERROR] Expected %u, found %u\n",
               (unsigned)NB_DEVICES,
               (unsigned)g_i3c_daa_count);
        return -1;
    }

    printf("[I3C] DAA completed, count=%u\n",
           (unsigned)g_i3c_daa_count);

    return 0;
}


int platform_ctrl_gpio(platform_gpio_t gpio, platform_gpio_state_t state) {
    switch (state) {
    case PLATFORM_GPIO_STATE_RESET:
        HAL_GPIO_WritePin(gpio.port, gpio.pin, GPIO_PIN_RESET);
        break;
    case PLATFORM_GPIO_STATE_SET:
        HAL_GPIO_WritePin(gpio.port, gpio.pin, GPIO_PIN_SET);
        break;
    case PLATFORM_GPIO_STATE_TOGGLE:
        HAL_GPIO_TogglePin(gpio.port, gpio.pin);
        break;
    default:
        return -1;
        break;
    }
    return 0;
}

/* profiling */

int platform_profiler_enable() {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk; // enable counter
    return 0;
}

int platform_profiler_disable() {
    // TODO: clear CoreDebug_DEMCR_TRCENA_Msk in DEMCR register
    // TODO: disable counter
    return 0;
}

uint32_t platform_profiler_get_timestamp() {
    return DWT->CYCCNT;
}

uint32_t platform_profiler_convert_to_us(uint32_t timestamp) {
    uint32_t tick_per_1us = SystemCoreClock / 1000000;
    return timestamp / tick_per_1us;
}

/* event handling */

int platform_enable_event(uint8_t id, platform_event_t event) {
    int res = 0;
    switch (event) {
    case PLATFORM_I3C_IBI_EVT:
        g_i3c_ibi_evt[id] = false;
        // TODO: abstract this
        // HAL_I3C_ActivateNotification(&hi3c2, NULL, LL_I3C_IER_IBIIE);
        // HAL_NVIC_EnableIRQ(I3C2_EV_IRQn);
        break;
    case PLATFORM_GPIO_IT_EVT:
        g_irq_evt[id] = false;
        // TODO: abstract this
        // HAL_NVIC_EnableIRQ(EXTI0_IRQn);
        // HAL_NVIC_EnableIRQ(EXTI6_IRQn);
        break;
    case PLATFORM_CAM_PIPE_FRAME_EVT:
        g_cam_pipe_frame_evt = false;
        HAL_NVIC_EnableIRQ(DCMIPP_IRQn);
        HAL_NVIC_EnableIRQ(CSI_IRQn);
        break;
    default:
        res = -1;
        break;
    }
    return res;
}

int platform_disable_event(uint8_t id, platform_event_t event) {

    int res = 0;
    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    i3c_instance_t instance = _get_i3c_instance(p_dev->bus); // TODO: check if instance is valid
    I3C_HandleTypeDef *hi3c = g_i3c_handles[instance];

    switch (event) {
    case PLATFORM_I3C_IBI_EVT:
        HAL_I3C_DeactivateNotification(hi3c, LL_I3C_IER_IBIIE);
        // HAL_NVIC_DisableIRQ(I3C2_EV_IRQn); // TODO: abstract this call
        g_i3c_ibi_evt[id] = false;
        break;
    case PLATFORM_GPIO_IT_EVT:
        // HAL_NVIC_DisableIRQ(EXTI0_IRQn);
        // HAL_NVIC_DisableIRQ(EXTI6_IRQn);
        g_irq_evt[id] = false;
        break;
    case PLATFORM_CAM_PIPE_FRAME_EVT:
        HAL_NVIC_DisableIRQ(DCMIPP_IRQn);
        HAL_NVIC_DisableIRQ(CSI_IRQn);
        g_cam_pipe_frame_evt = false;
        break;
    default:
        res = -1;
        break;
    }
    return res;
}

int platform_wait_for_event(uint8_t id, platform_event_t event, uint32_t timeout_ms) {

    int res = 0;
    uint64_t to_startlong = HAL_GetTick();
    uint32_t to_start = (uint32_t)to_startlong;
    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    i3c_instance_t instance = _get_i3c_instance(p_dev->bus); // TODO: check if instance is valid

    volatile bool *p_event_flag = NULL;

    switch (event) {
    case PLATFORM_GPIO_IT_EVT:
        if (g_pd9_frame.armed && g_pd9_frame.id == id) {
            /* The baseline was captured before triggering: retain IRQs received during the trigger call. */
            while (g_pd9_irq_diag.count == g_pd9_frame.generation && !_timeout_expire(to_start, timeout_ms)) {
            }
            uint32_t primask = __get_PRIMASK();
            __disable_irq();
            pd9_sample_t sample = _stream_diag_sample();
            res = sample.count != g_pd9_frame.generation ? 0 : -1;
            g_pd9_frame.armed = false;
            if (g_stream_diag.active && g_stream_diag.id == id) {
                g_stream_diag.wait_return = sample;
                g_stream_diag.wait_rc = res;
                g_stream_diag.wait_timeout_ms = timeout_ms;
                g_stream_diag.wait_seen = true;
            }
            __set_PRIMASK(primask);
            return res;
        }
        p_event_flag = &g_irq_evt[id];
        break;
    case PLATFORM_I3C_IBI_EVT:
        p_event_flag = &g_i3c_ibi_evt[id];
        break;
    case PLATFORM_I3C_DAA_EVT:
        p_event_flag = &g_i3c_daa_evt[instance];
        break;
    case PLATFORM_I3C_DMA_RX_EVT:
        p_event_flag = &g_i3c_dma_rx_evt[instance];
        break;
    case PLATFORM_CAM_PIPE_FRAME_EVT:
        p_event_flag = &g_cam_pipe_frame_evt;
        break;
    default:
        return -1;
    }

    while (!(*p_event_flag) && !_timeout_expire(to_start, timeout_ms))
        ;

    if (!(*p_event_flag)) {
        res = -1;
    }

    return res;
}

int platform_acknowledge_event(uint8_t id, platform_event_t event) {

    int res = 0;
    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    i3c_instance_t instance = _get_i3c_instance(p_dev->bus); // TODO: check if instance is valid

    switch (event) {
    case PLATFORM_GPIO_IT_EVT:
        g_irq_evt[id] = false;
        break;
    case PLATFORM_I3C_IBI_EVT:
        g_i3c_ibi_evt[id] = false;
        break;
    case PLATFORM_I3C_DAA_EVT:
        g_i3c_daa_evt[instance] = false;
        break;
    case PLATFORM_I3C_DMA_RX_EVT:
        g_i3c_dma_rx_evt[instance] = false;
        break;
    case PLATFORM_CAM_PIPE_FRAME_EVT:
        g_cam_pipe_frame_evt = false;
        break;
    default:
        res = -1;
        break;
    }
    return res;
}

int platform_get_event_status(uint8_t id, platform_event_t event, bool *active) {

    vl53l9_device_t *p_dev = vl53l9_get_device(id);
    i3c_instance_t instance = _get_i3c_instance(p_dev->bus); // TODO: check if instance is valid

    switch (event) {
    case PLATFORM_GPIO_IT_EVT:
        *active = g_irq_evt[id] ? true : false;
        break;
    case PLATFORM_I3C_IBI_EVT:
        *active = g_i3c_ibi_evt[id] ? true : false;
        break;
    case PLATFORM_I3C_DAA_EVT:
        *active = g_i3c_daa_evt[instance] ? true : false;
        break;
    case PLATFORM_I3C_DMA_RX_EVT:
        *active = g_i3c_dma_rx_evt[instance] ? true : false;
        break;
    case PLATFORM_CAM_PIPE_FRAME_EVT:
        *active = g_cam_pipe_frame_evt ? true : false;
        break;
    default:
        return -1;
    }

    return 0;
}

/* HAL callbacks */

void HAL_I3C_NotifyCallback(I3C_HandleTypeDef *hi3c, uint32_t eventId) {
    if ((eventId & EVENT_ID_IBI) == EVENT_ID_IBI) {
        I3C_CCCInfoTypeDef CCCInfo;
        if (HAL_I3C_GetCCCInfo(hi3c, EVENT_ID_IBI, &CCCInfo) != HAL_OK) {
            return; // error in handling event
        }
        if (CCCInfo.IBITgtPayload == 0) {
            ; // TODO: retrieve instance, instance id from payload and set flag accordingly
        }
    }
}

void HAL_I3C_CtrlRxCpltCallback(I3C_HandleTypeDef *hi3c) {
    i3c_instance_t instance = _get_i3c_instance(hi3c);
    g_i3c_dma_rx_evt[instance] = true;
}

void HAL_GPIO_EXTI_Falling_Callback(uint16_t GPIO_Pin) {
    for (int i = 0; i < NB_DEVICES; i++) {
        vl53l9_device_t *p_dev = vl53l9_get_device(i);
        if (GPIO_Pin == p_dev->intr.pin) {
            g_irq_evt[i] = true;
        }
    }
    if (GPIO_Pin == GPIO_PIN_9) {
        ++g_pd9_irq_diag.count;
        g_pd9_irq_diag.tick_ms = HAL_GetTick();
        g_pd9_irq_diag.pin = (GPIOD->IDR & GPIO_PIN_9) != 0U;
        g_pd9_irq_diag.attempt = g_stream_diag_attempt;
    }
}

void HAL_DCMIPP_PIPE_FrameEventCallback(DCMIPP_HandleTypeDef *hdcmipp, uint32_t Pipe) {
    if (Pipe == DCMIPP_PIPE0) {
        g_cam_pipe_frame_evt = true;
    }
}

/* csi interface */

int platform_start_csi_pipe(uint8_t *buff_csi) {
    if (HAL_OK != HAL_DCMIPP_CSI_PIPE_Start(&hdcmipp, DCMIPP_PIPE0, DCMIPP_VIRTUAL_CHANNEL0, (uint32_t)buff_csi,
                                            DCMIPP_MODE_CONTINUOUS)) {
        return -1;
    }
    return 0;
}

int platform_stop_csi_pipe(void) {
    if (HAL_OK != HAL_DCMIPP_CSI_PIPE_Stop(&hdcmipp, DCMIPP_PIPE0, DCMIPP_VIRTUAL_CHANNEL0)) {
        return -1;
    }
    return 0;
}

/* display */

int platform_display_enable() {
    return 0;
}

int platform_display_disable() {
    return 0;
}

int platform_display_set_color_lut(uint8_t layer_id) {
    return 0;
}

int platform_display_configure_layer(platform_display_layer_config_t *config, uint8_t layer_id) {
    return 0;
}

/* private functions **************************************************************************************************/

static int _timeout_expire(uint32_t to_start, uint32_t to_value) {
    uint64_t currentlong = HAL_GetTick();
    uint32_t current = (uint32_t)currentlong;

    return current >= to_start ? (current - to_start) >= to_value : (current + (0xffffffff - to_start) + 1) >= to_value;
}

static int _get_i3c_instance(I3C_HandleTypeDef *p_hi3c) {

    if (p_hi3c->Instance == I3C1) {
        return I3C_INSTANCE_1;
    } else if (p_hi3c->Instance == I3C2) {
        return I3C_INSTANCE_2;
    }
    return -1; // unsupported instance
}

static int _set_i3c_scl_freq(I3C_HandleTypeDef *p_hi3c, i3c_scl_freq_t freq) {

    I3C_TypeDef *p_instance = p_hi3c->Instance;
    HAL_I3C_ModeTypeDef mode = p_hi3c->Mode;

    if (HAL_I3C_DeInit(p_hi3c) != HAL_OK) {
        return -1;
    }

    p_hi3c->Instance = p_instance;
    p_hi3c->Mode = mode;

    switch (freq) {
    case I3C_SCL_FREQ_1MHZ:
        // Set SCL frequency to 1 MHz
        p_hi3c->Init.CtrlBusCharacteristic.SDAHoldTime = HAL_I3C_SDA_HOLD_TIME_1_5;
        p_hi3c->Init.CtrlBusCharacteristic.WaitTime = HAL_I3C_OWN_ACTIVITY_STATE_0;
        p_hi3c->Init.CtrlBusCharacteristic.SCLPPLowDuration = 0x63;
        p_hi3c->Init.CtrlBusCharacteristic.SCLI3CHighDuration = 0x63;
        p_hi3c->Init.CtrlBusCharacteristic.SCLODLowDuration = 0x63;
        p_hi3c->Init.CtrlBusCharacteristic.SCLI2CHighDuration = 0x63;
        p_hi3c->Init.CtrlBusCharacteristic.BusFreeDuration = 0x27;
        p_hi3c->Init.CtrlBusCharacteristic.BusIdleDuration = 0xc6;
        break;
    case I3C_SCL_FREQ_12_5MHZ:
        // Set SCL frequency to 12.5 MHz
        p_hi3c->Init.CtrlBusCharacteristic.SDAHoldTime = HAL_I3C_SDA_HOLD_TIME_1_5;
        p_hi3c->Init.CtrlBusCharacteristic.WaitTime = HAL_I3C_OWN_ACTIVITY_STATE_0;
        p_hi3c->Init.CtrlBusCharacteristic.SCLPPLowDuration = 0x07;
        p_hi3c->Init.CtrlBusCharacteristic.SCLI3CHighDuration = 0x07;
        p_hi3c->Init.CtrlBusCharacteristic.SCLODLowDuration = 0x47;
        p_hi3c->Init.CtrlBusCharacteristic.SCLI2CHighDuration = 0x00; // NOTE: not relevant
        p_hi3c->Init.CtrlBusCharacteristic.BusFreeDuration = 0x28;
        p_hi3c->Init.CtrlBusCharacteristic.BusIdleDuration = 0xc6;
        break;
    default:
        return -1; // Unsupported frequency
    }

    if (HAL_I3C_Init(p_hi3c) != HAL_OK) {
        return -1;
    }

    return 0;
}
