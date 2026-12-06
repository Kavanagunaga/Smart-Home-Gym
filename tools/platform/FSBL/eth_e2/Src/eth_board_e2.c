#include "main.h"
#include "eth_e1.h"
#include "ethernetif_e1.h"
#include "eth_rx_diag.h"
#include <stdio.h>

#define ETH_F_PINS (GPIO_PIN_4 | GPIO_PIN_7 | GPIO_PIN_10 | GPIO_PIN_11 | \
                    GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15)
static bool pins_ok;

bool eth_e1_security_configure(void) {
    __HAL_RCC_RIFSC_CLK_ENABLE();
    /* The peripheral must be secure before its bus master's SEC bit can be set. */
    HAL_RIF_RISC_SetSlaveSecureAttributes(RIF_RISC_PERIPH_INDEX_ETH1,
                                         RIF_ATTRIBUTE_SEC | RIF_ATTRIBUTE_PRIV);
    RIMC_MasterConfig_t desired = { .MasterCID = RIF_CID_1,
                                   .SecPriv = RIF_ATTRIBUTE_SEC | RIF_ATTRIBUTE_PRIV };
    HAL_RIF_RIMC_ConfigMasterAttributes(RIF_MASTER_INDEX_ETH1, &desired);
    RIMC_MasterConfig_t actual = {0};
    HAL_RIF_RIMC_GetConfigMasterAttributes(RIF_MASTER_INDEX_ETH1, &actual);
    uint32_t slave = HAL_RIF_RISC_GetSlaveSecureAttributes(RIF_RISC_PERIPH_INDEX_ETH1);
    printf("[E1 RIF] ETH1 master_cid_mask=0x%lX master_attr=0x%lX slave_attr=0x%lX\n",
           (unsigned long)actual.MasterCID, (unsigned long)actual.SecPriv, (unsigned long)slave);
    return actual.MasterCID == desired.MasterCID && actual.SecPriv == desired.SecPriv &&
           slave == desired.SecPriv;
}

void eth_e1_security_dump(void) {
    static bool captured;
    static RISAF_IllegalAccess_t first_fault;
    if (!captured) {
        /* This HAL getter clears fault flags: preserve the first snapshot in RAM. */
        HAL_RIF_RISAF_GetIllegalAccess(RISAF6, &first_fault);
        captured = true;
    }
    printf("[E1 RIF] RISAF6 first_error=0x%lX cid=0x%lX attr=0x%lX access=%lu addr=0x%08lX\n",
           (unsigned long)first_fault.ErrorType, (unsigned long)first_fault.Data.CID,
           (unsigned long)first_fault.Data.SecPriv, (unsigned long)first_fault.Data.AccessType,
           (unsigned long)first_fault.Data.Address);
}

void HAL_ETH_MspInit(ETH_HandleTypeDef *heth) {
    if (heth->Instance != ETH1) {
        return;
    }
    __HAL_RCC_ETH1MAC_CLK_ENABLE();
    __HAL_RCC_ETH1TX_CLK_ENABLE();
    __HAL_RCC_ETH1RX_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();
    HAL_GPIO_ConfigPinAttributes(GPIOF, ETH_F_PINS, GPIO_PIN_SEC | GPIO_PIN_PRIV);
    HAL_GPIO_ConfigPinAttributes(GPIOG, GPIO_PIN_11, GPIO_PIN_SEC | GPIO_PIN_PRIV);
    GPIO_InitTypeDef config = { .Pin = ETH_F_PINS, .Mode = GPIO_MODE_AF_PP,
                               .Pull = GPIO_NOPULL, .Speed = GPIO_SPEED_FREQ_HIGH,
                               .Alternate = GPIO_AF11_ETH1 };
    HAL_GPIO_Init(GPIOF, &config);
    config.Pin = GPIO_PIN_11;
    HAL_GPIO_Init(GPIOG, &config);
    pins_ok = true;
    for (unsigned bit = 0; bit < 16; ++bit) {
        uint16_t pin = (uint16_t)(1U << bit);
        if ((ETH_F_PINS & pin) != 0U) {
            uint32_t attr = 0;
            pins_ok &= HAL_GPIO_GetConfigPinAttributes(GPIOF, pin, &attr) == HAL_OK &&
                       attr == (GPIO_PIN_SEC | GPIO_PIN_PRIV);
        }
    }
    uint32_t attr = 0;
    pins_ok &= HAL_GPIO_GetConfigPinAttributes(GPIOG, GPIO_PIN_11, &attr) == HAL_OK &&
               attr == (GPIO_PIN_SEC | GPIO_PIN_PRIV);
    HAL_NVIC_SetPriority(ETH1_IRQn, 7, 0);
    HAL_NVIC_ClearPendingIRQ(ETH1_IRQn);
    HAL_NVIC_EnableIRQ(ETH1_IRQn);
}

bool eth_e1_pins_ok(void) {
    return pins_ok;
}

void ETH1_IRQHandler(void) {
    ethernetif_e2_irq_capture();
    HAL_ETH_IRQHandler(&g_e1_eth);
}
