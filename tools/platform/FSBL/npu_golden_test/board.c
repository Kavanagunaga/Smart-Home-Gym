#include "board.h"
#include "npu_memory.h"

#include "stm32n6xx_hal.h"
#include <stdint.h>
#include <stdio.h>

static UART_HandleTypeDef uart;

static void configure_clocks(void)
{
    if (HAL_PWREx_ConfigSupply(PWR_EXTERNAL_SOURCE_SUPPLY) != HAL_OK ||
        HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1) != HAL_OK)
        golden_fail("power", 0);

    /* Match the known SRAM build's PLL1 clock tree: CPU 600, IC6 300,
       IC11 400 MHz. Switch off the PLL paths before configuring PLL1. */
    RCC_OscInitTypeDef osc = {0};
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSIDiv = RCC_HSI_DIV1;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
        golden_fail("hsi", 0);

    RCC_ClkInitTypeDef clocks = {0};
    clocks.ClockType = RCC_CLOCKTYPE_CPUCLK | RCC_CLOCKTYPE_SYSCLK;
    clocks.CPUCLKSource = RCC_CPUCLKSOURCE_HSI;
    clocks.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    if (HAL_RCC_ClockConfig(&clocks) != HAL_OK)
        golden_fail("hsi_mux", 0);

    osc.OscillatorType = RCC_OSCILLATORTYPE_NONE;
    osc.PLL1.PLLState = RCC_PLL_ON;
    osc.PLL1.PLLSource = RCC_PLLSOURCE_HSI;
    osc.PLL1.PLLM = 4;
    osc.PLL1.PLLN = 75;
    osc.PLL1.PLLP1 = 1;
    osc.PLL1.PLLP2 = 1;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
        golden_fail("pll1", 0);

    clocks.ClockType |= RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2 |
                        RCC_CLOCKTYPE_PCLK4 | RCC_CLOCKTYPE_PCLK5;
    clocks.CPUCLKSource = RCC_CPUCLKSOURCE_IC1;
    clocks.SYSCLKSource = RCC_SYSCLKSOURCE_IC2_IC6_IC11;
    clocks.AHBCLKDivider = RCC_HCLK_DIV2;
    clocks.APB1CLKDivider = RCC_APB1_DIV1;
    clocks.APB2CLKDivider = RCC_APB2_DIV1;
    clocks.APB4CLKDivider = RCC_APB4_DIV1;
    clocks.APB5CLKDivider = RCC_APB5_DIV1;
    clocks.IC1Selection = (RCC_ICInitTypeDef){RCC_ICCLKSOURCE_PLL1, 2};
    clocks.IC2Selection = (RCC_ICInitTypeDef){RCC_ICCLKSOURCE_PLL1, 3};
    clocks.IC6Selection = (RCC_ICInitTypeDef){RCC_ICCLKSOURCE_PLL1, 4};
    clocks.IC11Selection = (RCC_ICInitTypeDef){RCC_ICCLKSOURCE_PLL1, 3};
    if (HAL_RCC_ClockConfig(&clocks) != HAL_OK)
        golden_fail("pll1_mux", 0);
}

void SysTick_Handler(void)
{
    HAL_IncTick();
}

int __io_putchar(int ch)
{
    if (!uart.Instance)
        return ch;
    uint8_t data = (uint8_t)ch;
    return HAL_UART_Transmit(&uart, &data, 1, 20) == HAL_OK ? ch : EOF;
}

void golden_fail(const char *stage, unsigned long status)
{
    printf("[GOLDEN ERROR] stage=%s status=0x%08lX\r\n", stage, status);
    for (;;)
        __WFI();
}

static void configure_uart(void)
{
    RCC_PeriphCLKInitTypeDef clock = {0};
    clock.PeriphClockSelection = RCC_PERIPHCLK_LPUART1;
    clock.Lpuart1ClockSelection = RCC_LPUART1CLKSOURCE_HSI;
    if (HAL_RCCEx_PeriphCLKConfig(&clock) != HAL_OK)
        golden_fail("uart_clock", 0);

    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_LPUART1_CLK_ENABLE();
    GPIO_InitTypeDef pins = {
        .Pin = GPIO_PIN_5 | GPIO_PIN_6, .Mode = GPIO_MODE_AF_PP,
        .Pull = GPIO_NOPULL, .Speed = GPIO_SPEED_FREQ_LOW, .Alternate = GPIO_AF3_LPUART1
    };
    HAL_GPIO_Init(GPIOE, &pins);
    uart.Instance = LPUART1;
    uart.Init = (UART_InitTypeDef){
        .BaudRate = 921600, .WordLength = UART_WORDLENGTH_8B, .StopBits = UART_STOPBITS_1,
        .Parity = UART_PARITY_NONE, .Mode = UART_MODE_TX_RX, .HwFlowCtl = UART_HWCONTROL_NONE,
        .OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE, .ClockPrescaler = UART_PRESCALER_DIV1
    };
    if (HAL_UART_Init(&uart) != HAL_OK)
        golden_fail("uart_init", HAL_UART_GetError(&uart));
    setvbuf(stdout, NULL, _IONBF, 0);
}

void board_init(void)
{
    HAL_Init();
    configure_uart();
    configure_clocks();
    if ((MPU->CTRL & MPU_CTRL_ENABLE_Msk) != 0U)
        golden_fail("dev_boot_mpu", MPU->CTRL);
    MEMSYSCTL->MSCR |= MEMSYSCTL_MSCR_ICACTIVE_Msk | MEMSYSCTL_MSCR_DCACTIVE_Msk;
    SCB_EnableICache();
    SCB_EnableDCache();

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk);
}

void board_init_npu(void)
{
    npu_configure_memory(false, golden_fail);
}
