# Standalone polling diagnostic. The existing D1 targets are inputs only.
ROOT := $(abspath ../../..)
TOOLCHAIN_DIR ?= $(HOME)/.local/share/stm32cube/bundles/gnu-tools-for-stm32/14.3.1+st.2/bin
CC := $(TOOLCHAIN_DIR)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN_DIR)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN_DIR)/arm-none-eabi-size
PYTHON ?= python3

TARGET := vl53l9-nucleo-n657_D1_i3c2_diag
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DUSE_NUCLEO_64 -DCONFIG_HW_X_NUCLEO_ARD -DNB_DEVICES=2
CORE := platform/FSBL/Core
HAL := platform/Drivers/STM32N6xx_HAL_Driver
INCLUDES := -I. $(addprefix -I$(ROOT)/,$(CORE)/Inc $(HAL)/Inc $(HAL)/Inc/Legacy \
 platform/Drivers/CMSIS/Device/ST/STM32N6xx/Include platform/Drivers/CMSIS/Include \
 platform/Drivers/BSP/STM32N6xx_Nucleo interface/vl53l9 drivers/vl53l9 app)
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O3 -g -Wall -Wextra \
 -ffunction-sections -fdata-sections -fstack-usage --specs=nano.specs

# The shared transport's idle guard links HAL_DMA_GetState. No DMA hardware is initialized.
HAL_MODULES := hal hal_cortex hal_dma hal_gpio hal_rcc hal_rcc_ex hal_pwr_ex hal_tim hal_uart hal_uart_ex
SHARED := $(addprefix $(CORE)/Src/,syscalls.c sysmem.c system_stm32n6xx_fsbl.c) \
 $(addprefix $(HAL)/Src/stm32n6xx_,$(addsuffix .c,$(HAL_MODULES))) drivers/vl53l9/vl53l9.c
STARTUP := $(CORE)/Startup/startup_stm32n657x0hxq_fsbl.s
OVERLAYS := main msp transport hal_i3c
OBJECTS := diagnostic.o $(addprefix generated/,$(addsuffix .o,$(OVERLAYS))) \
 $(addprefix obj/,$(SHARED:.c=.o) $(STARTUP:.s=.o))
LINKER := $(ROOT)/platform/FSBL/STM32N657X0HXQ.ld
D1_OVERLAY := $(ROOT)/platform/FSBL/dual_d1/overlay.py

.PHONY: all
all: $(TARGET).elf $(TARGET).bin

$(TARGET).elf: $(OBJECTS) $(LINKER) Makefile
	$(CC) $(CPU) -o $@ $(OBJECTS) -T$(LINKER) --specs=nosys.specs --specs=nano.specs \
	 -Wl,-Map=$(TARGET).map -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
	 -Wl,--wrap=HAL_I3C_AddDescToFrame,--wrap=HAL_I3C_Ctrl_Transmit,--wrap=HAL_I3C_Ctrl_Receive \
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

generated/main.c: $(ROOT)/$(CORE)/Src/main.c
generated/msp.c: $(ROOT)/$(CORE)/Src/stm32n6xx_hal_msp.c
generated/transport.c: $(ROOT)/interface/vl53l9/vl53l9_platform.c
generated/hal_i3c.c: $(ROOT)/$(HAL)/Src/stm32n6xx_hal_i3c.c
$(addprefix generated/,$(addsuffix .c,$(OVERLAYS))): generated/%.c: overlay.py $(D1_OVERLAY) Makefile
	$(PYTHON) -B overlay.py $* $@

diagnostic.o: diagnostic.c Makefile
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

generated/%.o: generated/%.c Makefile
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(OBJECTS:.o=.d)
