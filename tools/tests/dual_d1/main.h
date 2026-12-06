#ifndef D1_TEST_MAIN_H
#define D1_TEST_MAIN_H

#include <stdint.h>

typedef enum { HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
typedef struct { uint32_t State, ErrorCode; } DMA_HandleTypeDef;
typedef struct {
    uint32_t State, ErrorCode;
    DMA_HandleTypeDef *hdmacr, *hdmarx;
} I3C_HandleTypeDef;
typedef struct {
    struct { uint32_t MIPIMID, MIPIID, PartID, IDTSEL; } PID;
    uint32_t DCR;
} I3C_ENTDAAPayloadTypeDef;

#define HAL_I3C_ERROR_NONE 0U
#define I3C_RSTDAA_THEN_ENTDAA 1U
#define I3C_ONLY_ENTDAA 2U

HAL_StatusTypeDef HAL_I3C_Ctrl_DynAddrAssign(I3C_HandleTypeDef *, uint64_t *, uint32_t, uint32_t);
HAL_StatusTypeDef HAL_I3C_Get_ENTDAA_Payload_Info(I3C_HandleTypeDef *, uint64_t, I3C_ENTDAAPayloadTypeDef *);
HAL_StatusTypeDef HAL_I3C_Ctrl_SetDynAddr(I3C_HandleTypeDef *, uint8_t);
void HAL_Delay(uint32_t);
uint32_t HAL_GetTick(void);
void __disable_irq(void);
uint32_t __get_PRIMASK(void);
void __set_PRIMASK(uint32_t);

#endif
