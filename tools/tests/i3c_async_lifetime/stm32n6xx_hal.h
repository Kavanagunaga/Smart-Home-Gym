/* Host-only HAL boundary for the actual VL53L9 platform module. */
#ifndef TEST_STM32N6XX_HAL_H
#define TEST_STM32N6XX_HAL_H

#include <stddef.h>
#include <stdint.h>

typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef enum {
    HAL_I3C_STATE_RESET = 0x00, HAL_I3C_STATE_READY = 0x10,
    HAL_I3C_STATE_BUSY = 0x20, HAL_I3C_STATE_BUSY_TX = 0x21,
    HAL_I3C_STATE_BUSY_RX = 0x22, HAL_I3C_STATE_LISTEN = 0x30,
    HAL_I3C_STATE_ABORT = 0x60, HAL_I3C_STATE_ERROR = 0xe0
} HAL_I3C_StateTypeDef;
typedef enum {
    HAL_DMA_STATE_RESET, HAL_DMA_STATE_READY, HAL_DMA_STATE_BUSY,
    HAL_DMA_STATE_ERROR, HAL_DMA_STATE_ABORT, HAL_DMA_STATE_SUSPEND
} HAL_DMA_StateTypeDef;
typedef struct { volatile uint32_t CCR, CBR1; } DMA_Channel_TypeDef;
typedef struct {
    DMA_Channel_TypeDef *Instance;
    volatile HAL_DMA_StateTypeDef State;
    uint32_t ErrorCode;
} DMA_HandleTypeDef;
typedef struct { volatile uint32_t CFGR; } I3C_TypeDef;
extern I3C_TypeDef test_i3c_instances[2];
#define I3C1 (&test_i3c_instances[0])
#define I3C2 (&test_i3c_instances[1])
#define DMA_CCR_EN (1u << 0)
#define HAL_DMA_ERROR_NONE 0u
#define HAL_I3C_ERROR_NONE 0u
#define __SCB_DCACHE_LINE_SIZE 32u
#define I3C_CFGR_CDMAEN (1u << 0)
#define I3C_CFGR_RXDMAEN (1u << 1)
#define I3C_CFGR_TXDMAEN (1u << 2)
#define I3C_CFGR_SDMAEN (1u << 3)
#define READ_BIT(reg, mask) ((reg) & (mask))
#define __ALIGNED(n) __attribute__((aligned(n)))

typedef struct { uint8_t *pBuffer; uint32_t Size; } I3C_DataTypeDef;
typedef struct { uint32_t *pBuffer; uint32_t Size; } I3C_ControlTypeDef;
typedef struct {
    uint8_t TargetAddr;
    I3C_DataTypeDef TxBuf, RxBuf;
    uint32_t Direction;
} I3C_PrivateTypeDef;
typedef struct {
    I3C_ControlTypeDef CtrlBuf, StatusBuf;
    I3C_DataTypeDef TxBuf, RxBuf;
} I3C_XferTypeDef;
typedef struct {
    I3C_TypeDef *Instance;
    I3C_XferTypeDef *pXferData;
    const I3C_PrivateTypeDef *pPrivateDesc;
    DMA_HandleTypeDef *hdmacr, *hdmatx, *hdmarx, *hdmasr;
    volatile HAL_I3C_StateTypeDef State;
    volatile uint32_t ErrorCode;
} I3C_HandleTypeDef;

#define HAL_I3C_DIRECTION_WRITE 0u
#define HAL_I3C_DIRECTION_READ 1u
#define I3C_PRIVATE_WITHOUT_ARB_RESTART 0x10u
#define I3C_PRIVATE_WITHOUT_ARB_STOP 0x20u
#define I2C_PRIVATE_WITHOUT_ARB_STOP 0x30u
#define I2C_PRIVATE_WITH_ARB_RESTART 0x40u

uint32_t __get_PRIMASK(void);
void __disable_irq(void);
void __set_PRIMASK(uint32_t value);
HAL_I3C_StateTypeDef HAL_I3C_GetState(const I3C_HandleTypeDef *handle);
HAL_DMA_StateTypeDef HAL_DMA_GetState(const DMA_HandleTypeDef *handle);
HAL_StatusTypeDef HAL_I3C_AddDescToFrame(I3C_HandleTypeDef *, const void *,
                                      const I3C_PrivateTypeDef *, I3C_XferTypeDef *, uint8_t, uint32_t);
HAL_StatusTypeDef HAL_I3C_Ctrl_Transmit(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);
HAL_StatusTypeDef HAL_I3C_Ctrl_Receive(I3C_HandleTypeDef *, I3C_XferTypeDef *, uint32_t);
HAL_StatusTypeDef HAL_I3C_Ctrl_Receive_DMA(I3C_HandleTypeDef *, I3C_XferTypeDef *);
void SCB_CleanDCache_by_Addr(uint32_t *, int32_t);
void SCB_CleanInvalidateDCache_by_Addr(volatile void *, int32_t);
void SCB_InvalidateDCache_by_Addr(volatile void *, int32_t);
void HAL_Delay(uint32_t);

#endif
