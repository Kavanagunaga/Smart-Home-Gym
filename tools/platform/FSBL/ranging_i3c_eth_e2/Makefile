# Isolated, hand-maintained E2 target. Never invokes the ranging_i3c build.
ROOT := $(abspath ../../..)
VARIANT := $(ROOT)/platform/FSBL/eth_e2
E1 := $(ROOT)/platform/FSBL/eth_vis
TOOLCHAIN_DIR ?= $(HOME)/.local/share/stm32cube/bundles/gnu-tools-for-stm32/14.3.1+st.2/bin
CC := $(TOOLCHAIN_DIR)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN_DIR)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN_DIR)/arm-none-eabi-size
TARGET := vl53l9-nucleo-n657_ETH_E2
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DCONFIG_HW_X_NUCLEO_ARD -DUSE_NUCLEO_64 -DCONFIG_ETH_VIS_E2 -DVL53L9_TRANSFORM_LIGHT=1
INCLUDES := -I$(VARIANT)/Inc -I$(E1)/Core/Inc -I$(E1)/Inc -I$(E1)/Drivers/STM32N6xx_HAL_Driver/Inc \
 -I$(ROOT)/platform/FSBL/Core/Inc -I$(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Inc \
 -I$(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Inc/Legacy \
 -I$(ROOT)/platform/Drivers/CMSIS/Device/ST/STM32N6xx/Include -I$(ROOT)/platform/Drivers/CMSIS/Include \
 -I$(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo -I$(E1)/Drivers/lan8742 \
 -I$(E1)/Middlewares/lwip/src/include
INCLUDES += -I$(ROOT)/interface/vl53l9 -I$(ROOT)/drivers/vl53l9 -I$(ROOT)/app \
 -I$(ROOT)/app/vl53l9_utils -I$(ROOT)/app/vl53l9_app_common \
 -I$(ROOT)/lib/media-object/media-c/header-lib/include/public \
 -I$(ROOT)/lib/media-object/transform-c/header-lib/include/public \
 -I$(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/include \
 -I$(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public \
 -I$(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/public/vl53l9-transform-c \
 -I$(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/include/private
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O3 -g -Wall -ffunction-sections -fdata-sections -fstack-usage --specs=nano.specs
CORE := $(filter-out $(ROOT)/platform/FSBL/Core/Src/main.c,$(wildcard $(ROOT)/platform/FSBL/Core/Src/*.c))
HAL := $(wildcard $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Src/*.c)
TOF := $(wildcard $(ROOT)/interface/platform/*.c) $(wildcard $(ROOT)/interface/vl53l9/*.c) \
 $(wildcard $(ROOT)/drivers/vl53l9/*.c) $(wildcard $(ROOT)/app/vl53l9_app_common/*.c) \
 $(wildcard $(ROOT)/app/vl53l9_utils/*.c) \
 $(wildcard $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/src/*.c) \
 $(wildcard $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/src/*.c)
NETWORK := $(E1)/Src/eth_memory.c $(E1)/Src/eth_e1_identity.c
C_SOURCES := $(patsubst $(ROOT)/%,%,$(CORE) $(HAL) $(TOF) $(NETWORK) \
 $(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo/stm32n6xx_nucleo.c \
 $(VARIANT)/Core/Src/main.c $(wildcard $(VARIANT)/Src/*.c) \
 $(wildcard $(E1)/Drivers/STM32N6xx_HAL_Driver/Src/*.c) $(E1)/Drivers/lan8742/lan8742.c \
 $(wildcard $(E1)/Middlewares/lwip/src/core/*.c) \
 $(wildcard $(E1)/Middlewares/lwip/src/core/ipv4/*.c) $(E1)/Middlewares/lwip/src/netif/ethernet.c)
ASM_SOURCE := platform/FSBL/Core/Startup/startup_stm32n657x0hxq_fsbl.s
OBJECTS := $(addprefix obj/,$(C_SOURCES:.c=.o)) obj/$(ASM_SOURCE:.s=.o)
LINKER := $(E1)/STM32N657X0HXQ_eth.ld
.PHONY: all clean
all: $(TARGET).elf $(TARGET).bin
$(TARGET).elf: $(OBJECTS) $(LINKER)
	$(CC) $(CPU) -o $@ $(OBJECTS) -T$(LINKER) --specs=nosys.specs --specs=nano.specs \
	 -Wl,-Map=$(TARGET).map -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
	 -Wl,--cmse-implib -Wl,--out-implib=$(TARGET)_secure_nsclib.o -static -Wl,--start-group -lc -lm -Wl,--end-group
	$(SIZE) $@
$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@
obj/%.o: $(ROOT)/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@
obj/%.o: $(ROOT)/%.s Makefile
	@mkdir -p $(@D)
	$(CC) $(CPU) -x assembler-with-cpp -MMD -MP -c $< -o $@
clean:
	$(RM) $(OBJECTS) $(OBJECTS:.o=.d) $(OBJECTS:.o=.su) $(TARGET).elf $(TARGET).bin $(TARGET).map $(TARGET)_secure_nsclib.o
-include $(OBJECTS:.o=.d)
