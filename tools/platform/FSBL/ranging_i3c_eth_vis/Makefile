# Isolated, hand-maintained E1 target. Never invokes the ranging_i3c build.
ROOT := $(abspath ../../..)
VARIANT := $(ROOT)/platform/FSBL/eth_vis
TOOLCHAIN_DIR ?= $(HOME)/.local/share/stm32cube/bundles/gnu-tools-for-stm32/14.3.1+st.2/bin
CC := $(TOOLCHAIN_DIR)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN_DIR)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN_DIR)/arm-none-eabi-size
TARGET := vl53l9-nucleo-n657_ETH_E1
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DCONFIG_HW_X_NUCLEO_ARD -DUSE_NUCLEO_64 -DCONFIG_ETH_VIS_E1
INCLUDES := -I$(VARIANT)/Core/Inc -I$(VARIANT)/Inc -I$(VARIANT)/Drivers/STM32N6xx_HAL_Driver/Inc \
 -I$(ROOT)/platform/FSBL/Core/Inc -I$(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Inc \
 -I$(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Inc/Legacy \
 -I$(ROOT)/platform/Drivers/CMSIS/Device/ST/STM32N6xx/Include -I$(ROOT)/platform/Drivers/CMSIS/Include \
 -I$(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo -I$(VARIANT)/Drivers/lan8742 \
 -I$(VARIANT)/Middlewares/lwip/src/include
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O3 -g -Wall -ffunction-sections -fdata-sections -fstack-usage
CORE := $(filter-out $(ROOT)/platform/FSBL/Core/Src/main.c,$(wildcard $(ROOT)/platform/FSBL/Core/Src/*.c))
HAL := $(wildcard $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Src/*.c)
C_SOURCES := $(patsubst $(ROOT)/%,%,$(CORE) $(HAL) \
 $(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo/stm32n6xx_nucleo.c \
 $(VARIANT)/Core/Src/main.c $(wildcard $(VARIANT)/Src/*.c) \
 $(wildcard $(VARIANT)/Drivers/STM32N6xx_HAL_Driver/Src/*.c) $(VARIANT)/Drivers/lan8742/lan8742.c \
 $(wildcard $(VARIANT)/Middlewares/lwip/src/core/*.c) \
 $(wildcard $(VARIANT)/Middlewares/lwip/src/core/ipv4/*.c) $(VARIANT)/Middlewares/lwip/src/netif/ethernet.c)
ASM_SOURCE := platform/FSBL/Core/Startup/startup_stm32n657x0hxq_fsbl.s
OBJECTS := $(addprefix obj/,$(C_SOURCES:.c=.o)) obj/$(ASM_SOURCE:.s=.o)
LINKER := $(VARIANT)/STM32N657X0HXQ_eth.ld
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
