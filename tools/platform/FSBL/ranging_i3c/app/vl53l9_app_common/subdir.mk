################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (14.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
/home/shreyas/gym-station/tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/app/vl53l9_app_common/vl53l9_app_common.c 

OBJS += \
./app/vl53l9_app_common/vl53l9_app_common.o 

C_DEPS += \
./app/vl53l9_app_common/vl53l9_app_common.d 


# Each subdirectory must supply rules for building sources it contributes
app/vl53l9_app_common/vl53l9_app_common.o: /home/shreyas/gym-station/tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/app/vl53l9_app_common/vl53l9_app_common.c app/vl53l9_app_common/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m55 -std=gnu11 -g -DUSE_HAL_DRIVER -DCONFIG_HW_X_NUCLEO_ARD -DSTM32N657xx -DUSE_NUCLEO_64 -DVL53L9_TRANSFORM_LIGHT=1 -c -I../Core/Inc -I../../Drivers/STM32N6xx_HAL_Driver/Inc -I../../Drivers/CMSIS/Device/ST/STM32N6xx/Include -I../../Drivers/STM32N6xx_HAL_Driver/Inc/Legacy -I../../Drivers/BSP/STM32N6xx_Nucleo -I../../Drivers/CMSIS/Include -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/private -I../../../lib/media-object/media-c/header-lib/include/public -I../../../lib/media-object/transform-c/header-lib/include/public -I../../../interface/vl53l9 -I../../../drivers/vl53l9 -I../../../app -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/include -I../../../app/vl53l9_utils -I../../../app/vl53l9_app_common -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public/vl53l9-transform-c -O3 -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -mcmse -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -o "$@"

clean: clean-app-2f-vl53l9_app_common

clean-app-2f-vl53l9_app_common:
	-$(RM) ./app/vl53l9_app_common/vl53l9_app_common.cyclo ./app/vl53l9_app_common/vl53l9_app_common.d ./app/vl53l9_app_common/vl53l9_app_common.o ./app/vl53l9_app_common/vl53l9_app_common.su

.PHONY: clean-app-2f-vl53l9_app_common

