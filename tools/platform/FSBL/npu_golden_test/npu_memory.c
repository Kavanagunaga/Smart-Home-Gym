#include "npu_memory.h"
#include "stm32n6xx_hal.h"

/* Refuse to replace a different enabled policy on an audited RISAF slot. */
static void grant_risaf(RISAF_TypeDef *controller, uint32_t slot, uint32_t start, uint32_t last, npu_failure_fn fail)
{
    const RISAF_BaseRegionConfig_t policy = {
        .StartAddress = start, .EndAddress = last, .Filtering = RISAF_FILTER_ENABLE,
        .Secure = RIF_ATTRIBUTE_SEC, .PrivWhitelist = RIF_CID_1,
        .ReadWhitelist = RIF_CID_1, .WriteWhitelist = RIF_CID_1
    };
    RISAF_BaseRegionConfig_t actual;
    HAL_RIF_RISAF_GetConfigBaseRegion(controller, slot, &actual);
    if (!actual.Filtering) {
        HAL_RIF_RISAF_ConfigBaseRegion(controller, slot, &policy);
        HAL_RIF_RISAF_GetConfigBaseRegion(controller, slot, &actual);
    }
    if (actual.Filtering != policy.Filtering || actual.Secure != policy.Secure ||
        actual.PrivWhitelist != policy.PrivWhitelist || actual.ReadWhitelist != policy.ReadWhitelist ||
        actual.WriteWhitelist != policy.WriteWhitelist || actual.StartAddress != start ||
        (actual.EndAddress | UINT32_C(0xFFF)) != last)
        fail("risaf_readback", (uintptr_t)controller);
}

void npu_configure_memory(bool lower_sram2, npu_failure_fn fail)
{
    __HAL_RCC_RAMCFG_CLK_ENABLE();
    RAMCFG_SRAM3_AXI_S->CR &= ~RAMCFG_CR_SRAMSD;
    RAMCFG_SRAM4_AXI_S->CR &= ~RAMCFG_CR_SRAMSD;
    RAMCFG_SRAM5_AXI_S->CR &= ~RAMCFG_CR_SRAMSD;
    RAMCFG_SRAM6_AXI_S->CR &= ~RAMCFG_CR_SRAMSD;
    __HAL_RCC_AXISRAM3_MEM_CLK_ENABLE();
    __HAL_RCC_AXISRAM4_MEM_CLK_ENABLE();
    __HAL_RCC_AXISRAM5_MEM_CLK_ENABLE();
    __HAL_RCC_AXISRAM6_MEM_CLK_ENABLE();
    RCC->MEMRSTCR = RCC_MEMRSTCR_AXISRAM3RSTC | RCC_MEMRSTCR_AXISRAM4RSTC |
                    RCC_MEMRSTCR_AXISRAM5RSTC | RCC_MEMRSTCR_AXISRAM6RSTC;

    __HAL_RCC_RISAF_CLK_ENABLE();
    __HAL_RCC_RIFSC_CLK_ENABLE();
    __HAL_RCC_NPU_CLK_ENABLE();
    __HAL_RCC_NPU_FORCE_RESET();
    __HAL_RCC_NPU_RELEASE_RESET();
    __HAL_RCC_CACHEAXI_CLK_ENABLE();
    __HAL_RCC_CACHEAXI_FORCE_RESET();
    __HAL_RCC_CACHEAXI_RELEASE_RESET();
    __HAL_RCC_CACHEAXI_CLK_DISABLE();

    const RIMC_MasterConfig_t master = {
        .MasterCID = RIF_CID_1, .SecPriv = RIF_ATTRIBUTE_SEC | RIF_ATTRIBUTE_PRIV
    };
    HAL_RIF_RISC_SetSlaveSecureAttributes(RIF_RISC_PERIPH_INDEX_NPU, master.SecPriv);
    HAL_RIF_RIMC_ConfigMasterAttributes(RIF_MASTER_INDEX_NPU, &master);
    RIMC_MasterConfig_t actual = {0};
    HAL_RIF_RIMC_GetConfigMasterAttributes(RIF_MASTER_INDEX_NPU, &actual);
    if (actual.MasterCID != master.MasterCID || actual.SecPriv != master.SecPriv ||
        HAL_RIF_RISC_GetSlaveSecureAttributes(RIF_RISC_PERIPH_INDEX_NPU) != master.SecPriv)
        fail("npu_rif_readback", actual.SecPriv);

    /* AXISRAM1/2 filters take bank-relative offsets. The three NPU
       interconnect filters see bus addresses. Leave Boot ROM slots alone. */
    grant_risaf(RISAF2_S, RISAF_REGION_3, 0x64000, 0xFFFFF, fail);
    grant_risaf(RISAF3_S, RISAF_REGION_3, 0x80000, 0xFFFFF, fail);
    if (lower_sram2)
        grant_risaf(RISAF3_S, RISAF_REGION_4, 0x08000, 0x7FFFF, fail);
    grant_risaf(RISAF4_S, RISAF_REGION_1, 0, RISAF4_LIMIT_ADDRESS_SPACE_SIZE, fail);
    grant_risaf(RISAF5_S, RISAF_REGION_1, 0, RISAF5_LIMIT_ADDRESS_SPACE_SIZE, fail);
    grant_risaf(RISAF6_S, RISAF_REGION_1, 0, RISAF6_LIMIT_ADDRESS_SPACE_SIZE, fail);
    __HAL_RCC_AXISRAM1_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM2_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM3_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM4_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM5_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_AXISRAM6_MEM_CLK_SLEEP_ENABLE();
    __HAL_RCC_RIFSC_CLK_SLEEP_ENABLE();
    __HAL_RCC_RISAF_CLK_SLEEP_ENABLE();
    __HAL_RCC_NPU_CLK_SLEEP_ENABLE();
    __DSB();
    __ISB();
}
