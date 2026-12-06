# Independent D1 RAM-loaded target. Source overlays are generated locally.
ROOT := $(abspath ../../..)
VARIANT := $(ROOT)/platform/FSBL/dual_d1
TOOLCHAIN_DIR ?= $(HOME)/.local/share/stm32cube/bundles/gnu-tools-for-stm32/14.3.1+st.2/bin
CC := $(TOOLCHAIN_DIR)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN_DIR)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN_DIR)/arm-none-eabi-size
PYTHON ?= python3

TARGET ?= vl53l9-nucleo-n657_D1
BUILD_MAKEFILES := $(MAKEFILE_LIST)
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DUSE_NUCLEO_64 -DCONFIG_HW_X_NUCLEO_ARD -DNB_DEVICES=2 $(D1_EXTRA_DEFINES)
INCLUDES := $(addprefix -I$(ROOT)/,platform/FSBL/dual_d1/Inc platform/FSBL/Core/Inc \
 platform/Drivers/STM32N6xx_HAL_Driver/Inc platform/Drivers/STM32N6xx_HAL_Driver/Inc/Legacy \
 platform/Drivers/CMSIS/Device/ST/STM32N6xx/Include platform/Drivers/CMSIS/Include \
 platform/Drivers/BSP/STM32N6xx_Nucleo interface/vl53l9 drivers/vl53l9 app)
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O3 -g -Wall -ffunction-sections -fdata-sections -fstack-usage --specs=nano.specs

CORE_DIR := $(ROOT)/platform/FSBL/Core/Src
CORE := $(filter-out $(addprefix $(CORE_DIR)/,main.c $(D1_CORE_EXCLUDE)),$(wildcard $(CORE_DIR)/*.c))
HAL := $(wildcard $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Src/*.c)
C_SOURCES := $(patsubst $(ROOT)/%,%,$(CORE) $(HAL) \
 $(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo/stm32n6xx_nucleo.c \
 $(ROOT)/drivers/vl53l9/vl53l9.c $(VARIANT)/Src/d1_board.c $(VARIANT)/Src/d1_control.c $(VARIANT)/Src/d1_bus_trace.c)
STARTUP := platform/FSBL/Core/Startup/startup_stm32n657x0hxq_fsbl.s
OVERLAYS := main event transport $(D1_EXTRA_OVERLAYS)
OBJECTS := $(addprefix generated/,$(addsuffix .o,$(OVERLAYS))) $(addprefix obj/,$(C_SOURCES:.c=.o)) obj/$(STARTUP:.s=.o)
LINKER := $(ROOT)/platform/FSBL/STM32N657X0HXQ.ld

.PHONY: all
all: $(TARGET).elf $(TARGET).bin

$(TARGET).elf: $(OBJECTS) $(LINKER)
	$(CC) $(CPU) -o $@ $(OBJECTS) -T$(LINKER) --specs=nosys.specs --specs=nano.specs \
	 -Wl,-Map=$(TARGET).map -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
	 -Wl,--wrap=HAL_I3C_AddDescToFrame,--wrap=HAL_I3C_Ctrl_Transmit,--wrap=HAL_I3C_Ctrl_Receive \
	 -Wl,--cmse-implib -Wl,--out-implib=$(TARGET)_secure_nsclib.o -static -Wl,--start-group -lc -lm -Wl,--end-group
	$(SIZE) $@

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@

obj/%.o: $(ROOT)/%.c $(BUILD_MAKEFILES)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

obj/%.o: $(ROOT)/%.s $(BUILD_MAKEFILES)
	@mkdir -p $(@D)
	$(CC) $(CPU) -x assembler-with-cpp -MMD -MP -c $< -o $@

generated/main.c: $(ROOT)/platform/FSBL/Core/Src/main.c
generated/event.c: $(ROOT)/interface/platform/platform_utils.c
generated/transport.c: $(ROOT)/interface/vl53l9/vl53l9_platform.c
generated/msp.c: $(ROOT)/platform/FSBL/Core/Src/stm32n6xx_hal_msp.c
$(addprefix generated/,$(addsuffix .c,$(OVERLAYS))): generated/%.c: $(VARIANT)/overlay.py $(BUILD_MAKEFILES)
	$(PYTHON) $(VARIANT)/overlay.py $(D1_OVERLAY_FLAGS) $* $@

generated/%.o: generated/%.c $(BUILD_MAKEFILES)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(OBJECTS:.o=.d)
