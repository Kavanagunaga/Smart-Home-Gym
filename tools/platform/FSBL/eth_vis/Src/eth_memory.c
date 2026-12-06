#include "main.h"
#include "eth_e1.h"
#include "lwipopts.h"
#include <stdio.h>
#include <string.h>

extern uint8_t __eth_desc_start[], __eth_desc_end[], __eth_data_start[], __eth_data_end[];
uint8_t g_eth_lwip_heap[MEM_SIZE + 64U] __attribute__((section(".eth_data.heap"), aligned(32)));
static uint32_t entry_mpu_control;

bool eth_e1_memory_configure(void) {
    entry_mpu_control = MPU->CTRL;
    /* Never replace an active boot MPU map based on assumptions about its regions. */
    if ((entry_mpu_control & MPU_CTRL_ENABLE_Msk) != 0U) {
        return false;
    }
    uint32_t count = (MPU->TYPE & MPU_TYPE_DREGION_Msk) >> MPU_TYPE_DREGION_Pos;
    if (count < 2U) {
        return false;
    }
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U) {
        SCB_CleanInvalidateDCache_by_Addr((void *)ETH_E1_DESC_BASE,
                                        ETH_E1_MEMORY_END - ETH_E1_DESC_BASE);
    }
    /* Inactive regions must not become active accidentally when enabling the MPU. */
    for (uint32_t i = 0; i < count; ++i) {
        MPU->RNR = i;
        MPU->RLAR = 0;
    }
    MPU_Attributes_InitTypeDef attr = { .Number = MPU_ATTRIBUTES_NUMBER0,
                                      .Attributes = INNER_OUTER(MPU_DEVICE_NGNRNE) };
    HAL_MPU_ConfigMemoryAttributes(&attr);
    attr.Number = MPU_ATTRIBUTES_NUMBER1;
    attr.Attributes = INNER_OUTER(MPU_NOT_CACHEABLE);
    HAL_MPU_ConfigMemoryAttributes(&attr);
    MPU_Region_InitTypeDef region = {
        .Enable = MPU_REGION_ENABLE, .Number = MPU_REGION_NUMBER0,
        .BaseAddress = ETH_E1_DESC_BASE, .LimitAddress = ETH_E1_DATA_BASE - 1U,
        .AttributesIndex = MPU_ATTRIBUTES_NUMBER0, .AccessPermission = MPU_REGION_PRIV_RW,
        .DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE, .IsShareable = MPU_ACCESS_NOT_SHAREABLE
    };
    HAL_MPU_ConfigRegion(&region);
    region.Number = MPU_REGION_NUMBER1;
    region.BaseAddress = ETH_E1_DATA_BASE;
    region.LimitAddress = ETH_E1_MEMORY_END - 1U;
    region.AttributesIndex = MPU_ATTRIBUTES_NUMBER1;
    HAL_MPU_ConfigRegion(&region);
    HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
    __DSB();
    __ISB();
    bool valid = (MPU->MAIR0 & 0xffffU) ==
                 (INNER_OUTER(MPU_DEVICE_NGNRNE) | (INNER_OUTER(MPU_NOT_CACHEABLE) << 8));
    for (uint32_t i = 0; i < 2; ++i) {
        MPU->RNR = i;
        uint32_t base = i == 0U ? ETH_E1_DESC_BASE : ETH_E1_DATA_BASE;
        uint32_t limit = i == 0U ? ETH_E1_DATA_BASE - 1U : ETH_E1_MEMORY_END - 1U;
        valid &= (MPU->RBAR & MPU_RBAR_BASE_Msk) == base &&
                 (MPU->RBAR & MPU_RBAR_XN_Msk) != 0U &&
                 (MPU->RLAR & MPU_RLAR_LIMIT_Msk) == (limit & MPU_RLAR_LIMIT_Msk) &&
                 (MPU->RLAR & MPU_RLAR_EN_Msk) != 0U;
    }
    __set_PRIMASK(primask);
    if (!valid) {
        return false;
    }
    return true;
}

void eth_e1_memory_initialize(void) {
    /* NOLOAD storage is not initialized by the original startup's .bss loop. */
    for (uintptr_t address = (uintptr_t)__eth_desc_start; address < (uintptr_t)__eth_desc_end;
         address += sizeof(uint32_t)) {
        *(volatile uint32_t *)address = 0;
    }
    memset(__eth_data_start, 0, (uintptr_t)__eth_data_end - (uintptr_t)__eth_data_start);
}

void eth_e1_memory_log(void) {
    printf("[E1 MEM] entry_mpu=0x%08lX mpu=0x%08lX dcache=%lu\n",
           (unsigned long)entry_mpu_control, (unsigned long)MPU->CTRL,
           (unsigned long)((SCB->CCR & SCB_CCR_DC_Msk) != 0U));
    printf("[E1 MEM] desc=%p..%p Device data=%p..%p Normal-NC\n",
           (void *)__eth_desc_start, (void *)__eth_desc_end,
           (void *)__eth_data_start, (void *)__eth_data_end);
    for (uint32_t i = 0; i < 2; ++i) {
        MPU->RNR = i;
        printf("[E1 MPU] region=%lu RBAR=0x%08lX RLAR=0x%08lX\n",
               (unsigned long)i, (unsigned long)MPU->RBAR, (unsigned long)MPU->RLAR);
    }
}
