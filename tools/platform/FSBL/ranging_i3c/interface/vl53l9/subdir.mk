################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (14.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
/home/shreyas/gym-station/tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/interface/vl53l9/vl53l9_device_conf.c \
/home/shreyas/gym-station/tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/interface/vl53l9/vl53l9_platform.c 

OBJS += \
./interface/vl53l9/vl53l9_device_conf.o \
./interface/vl53l9/vl53l9_platform.o 

C_DEPS += \
./interface/vl53l9/vl53l9_device_conf.d \
./interface/vl53l9/vl53l9_platform.d 


# Each subdirectory must supply rules for building sources it contributes
interface/vl53l9/vl53l9_device_conf.o: /home/shreyas/gym-station/tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/interface/vl53l9/vl53l9_device_conf.c interface/vl53l9/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m55 -std=gnu11 -g -DUSE_HAL_DRIVER -DCONFIG_HW_X_NUCLEO_ARD -DSTM32N657xx -DUSE_NUCLEO_64 -DVL53L9_TRANSFORM_LIGHT=1 -c -I../Core/Inc -I../../Drivers/STM32N6xx_HAL_Driver/Inc -I../../Drivers/CMSIS/Device/ST/STM32N6xx/Include -I../../Drivers/STM32N6xx_HAL_Driver/Inc/Legacy -I../../Drivers/BSP/STM32N6xx_Nucleo -I../../Drivers/CMSIS/Include -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/private -I../../../lib/media-object/media-c/header-lib/include/public -I../../../lib/media-object/transform-c/header-lib/include/public -I../../../interface/vl53l9 -I../../../drivers/vl53l9 -I../../../app -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/include -I../../../app/vl53l9_utils -I../../../app/vl53l9_app_common -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public/vl53l9-transform-c -O3 -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -mcmse -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -o "$@"
interface/vl53l9/vl53l9_platform.o: /home/shreyas/gym-station/tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1/interface/vl53l9/vl53l9_platform.c interface/vl53l9/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m55 -std=gnu11 -g -DUSE_HAL_DRIVER -DCONFIG_HW_X_NUCLEO_ARD -DSTM32N657xx -DUSE_NUCLEO_64 -DVL53L9_TRANSFORM_LIGHT=1 -c -I../Core/Inc -I../../Drivers/STM32N6xx_HAL_Driver/Inc -I../../Drivers/CMSIS/Device/ST/STM32N6xx/Include -I../../Drivers/STM32N6xx_HAL_Driver/Inc/Legacy -I../../Drivers/BSP/STM32N6xx_Nucleo -I../../Drivers/CMSIS/Include -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/private -I../../../lib/media-object/media-c/header-lib/include/public -I../../../lib/media-object/transform-c/header-lib/include/public -I../../../interface/vl53l9 -I../../../drivers/vl53l9 -I../../../app -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/include -I../../../app/vl53l9_utils -I../../../app/vl53l9_app_common -I../../../lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public/vl53l9-transform-c -O3 -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -mcmse -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -o "$@"

clean: clean-interface-2f-vl53l9

clean-interface-2f-vl53l9:
	-$(RM) ./interface/vl53l9/vl53l9_device_conf.cyclo ./interface/vl53l9/vl53l9_device_conf.d ./interface/vl53l9/vl53l9_device_conf.o ./interface/vl53l9/vl53l9_device_conf.su ./interface/vl53l9/vl53l9_platform.cyclo ./interface/vl53l9/vl53l9_platform.d ./interface/vl53l9/vl53l9_platform.o ./interface/vl53l9/vl53l9_platform.su

.PHONY: clean-interface-2f-vl53l9

