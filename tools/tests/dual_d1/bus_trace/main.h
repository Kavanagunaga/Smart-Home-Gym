#ifndef D1_BUS_TRACE_TEST_MAIN_H
#define D1_BUS_TRACE_TEST_MAIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Host-only HAL boundary. The target build compiles against the installed HAL. */
typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef struct {
    volatile uint32_t SER, EVR, IER, CFGR, TIMINGR0, TIMINGR1;
} I3C_TypeDef;
typedef struct {
    I3C_TypeDef *Instance;
    uint32_t State, ErrorCode, TxXferCount, RxXferCount;
} I3C_HandleTypeDef;
typedef struct { uint32_t *pBuffer; uint32_t Size; } I3C_ControlTypeDef;
typedef struct { uint8_t *pBuffer; uint32_t Size; } I3C_DataTypeDef;
typedef struct {
    I3C_ControlTypeDef CtrlBuf, StatusBuf;
    I3C_DataTypeDef TxBuf, RxBuf;
} I3C_XferTypeDef;
typedef struct {
    uint8_t TargetAddr;
    I3C_DataTypeDef TxBuf, RxBuf;
    uint32_t Direction;
} I3C_PrivateTypeDef;
typedef struct I3C_CCCTypeDef I3C_CCCTypeDef;

extern I3C_TypeDef test_i3c1, test_i3c2;
#define I3C1 (&test_i3c1)
#define I3C2 (&test_i3c2)
#define I3C_SER_ANACK 0x100U
#define I3C_SER_DNACK 0x200U
#define HAL_I3C_ERROR_ADDRESS_NACK I3C_SER_ANACK
#define HAL_I3C_ERROR_DATA_NACK I3C_SER_DNACK
#define HAL_I3C_ERROR_SIZE 0x00100000U
#define HAL_I3C_STATE_READY 0x10U
#define HAL_I3C_DIRECTION_WRITE 0U
#define HAL_I3C_DIRECTION_READ 0x00010000U
#define I2C_PRIVATE_WITHOUT_ARB_STOP 0xA0000004U
#define I3C_PRIVATE_WITHOUT_ARB_STOP 0x90000004U

uint32_t HAL_GetTick(void);

#endif
