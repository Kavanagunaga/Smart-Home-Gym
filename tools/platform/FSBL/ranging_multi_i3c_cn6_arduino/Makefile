# Standalone secure RAM target for ST's separate-bus ranging_multi_i3c example.
ROOT := $(abspath ../../..)
DUAL := $(CURDIR)
include route.mk

ifeq ($(I3C2_ROUTE),cn2)
CN2_DAA_MODE ?= rstdaa_entdaa
ifeq ($(CN2_DAA_MODE),only_entdaa)
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-entdaa/
ROUTE_DEFINES += -DCN2_DAA_ONLY_ENTDAA
else ifneq ($(CN2_DAA_MODE),rstdaa_entdaa)
$(error CN2_DAA_MODE must be rstdaa_entdaa or only_entdaa)
endif
ROUTE_DEFINES += -DCN2_DAA_MODE_NAME=\"$(CN2_DAA_MODE)\"
endif

CN2_POLL_FRAME_READY ?= 0
ifeq ($(CN2_POLL_FRAME_READY),1)
ifneq ($(I3C2_ROUTE)/$(CN2_DAA_MODE),cn2/only_entdaa)
$(error CN2_POLL_FRAME_READY=1 requires I3C2_ROUTE=cn2 and CN2_DAA_MODE=only_entdaa)
endif
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-poll/
ROUTE_DEFINES += -DCN2_POLL_FRAME_READY
else ifneq ($(CN2_POLL_FRAME_READY),0)
$(error CN2_POLL_FRAME_READY must be 0 or 1)
endif

CN2_LDD_DIAG ?= 0
ifeq ($(CN2_LDD_DIAG),1)
ifneq ($(I3C2_ROUTE)/$(CN2_DAA_MODE)/$(CN2_POLL_FRAME_READY),cn2/only_entdaa/1)
$(error CN2_LDD_DIAG=1 requires CN2 ENTDAA-only with CN2_POLL_FRAME_READY=1)
endif
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-ldd/
ROUTE_DEFINES += -DCN2_LDD_DIAG
LDD_DIAG_SOURCE := platform/FSBL/ranging_multi_i3c_cn6_arduino/dual_cn2_ldd_diag.c
else ifneq ($(CN2_LDD_DIAG),0)
$(error CN2_LDD_DIAG must be 0 or 1)
endif

TOOLCHAIN_DIR ?= $(HOME)/.local/share/stm32cube/bundles/gnu-tools-for-stm32/14.3.1+st.2/bin
CC := $(TOOLCHAIN_DIR)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN_DIR)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN_DIR)/arm-none-eabi-size
PYTHON ?= python3
TARGET := $(BUILD_PREFIX)vl53l9-nucleo-n657_multi_i3c_$(I3C2_ROUTE)_arduino
CORE := platform/FSBL/Core
DRIVERS := platform/Drivers
HAL := $(DRIVERS)/STM32N6xx_HAL_Driver
TRANSFORM := lib/transform/vl53l9-transform-c
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DUSE_NUCLEO_64 -DVL53L9_TRANSFORM_LIGHT=1 \
 -DCONFIG_HW_STEVAL_CAM -DCONFIG_HW_X_NUCLEO_ARD -DCONF_SHARED_I3C_BUS=0 $(ROUTE_DEFINES)
INCLUDES := -I. $(addprefix -I$(ROOT)/,$(CORE)/Inc $(HAL)/Inc $(HAL)/Inc/Legacy \
 $(DRIVERS)/CMSIS/Device/ST/STM32N6xx/Include $(DRIVERS)/CMSIS/Include $(DRIVERS)/BSP/STM32N6xx_Nucleo \
 interface/vl53l9 drivers/vl53l9 app app/vl53l9_utils app/vl53l9_app_common \
 lib/media-object/media-c/header-lib/include/public lib/media-object/transform-c/header-lib/include/public \
 $(TRANSFORM)/vl53l9-transform-c-algos/include $(TRANSFORM)/vl53l9-transform-c-lib/include/public \
 $(TRANSFORM)/vl53l9-transform-c-lib/include/private)
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O3 -g -Wall \
 -ffunction-sections -fdata-sections -fstack-usage --specs=nano.specs

HAL_MODULES := hal hal_cortex hal_dcmipp hal_dma hal_dma_ex hal_exti hal_gpio hal_i3c \
 hal_pwr hal_pwr_ex hal_rcc hal_rcc_ex hal_rif hal_tim hal_tim_ex hal_uart hal_uart_ex
SHARED := $(addprefix $(CORE)/Src/,stm32n6xx_it.c syscalls.c sysmem.c system_stm32n6xx_fsbl.c) \
 $(addprefix $(HAL)/Src/stm32n6xx_,$(addsuffix .c,$(HAL_MODULES))) \
 $(DRIVERS)/BSP/STM32N6xx_Nucleo/stm32n6xx_nucleo.c \
 drivers/vl53l9/vl53l9.c interface/vl53l9/vl53l9_platform.c interface/vl53l9/vl53l9_device_conf.c \
 app/vl53l9_app_common/vl53l9_app_common.c app/vl53l9_utils/vl53l9_utils.c
SHARED += $(patsubst $(ROOT)/%,%,$(wildcard $(ROOT)/$(TRANSFORM)/*/src/*.c))
SHARED := $(filter-out $(CN2_HAL_SOURCE),$(SHARED)) $(CN2_SOURCE) $(LDD_DIAG_SOURCE)
STARTUP := $(CORE)/Startup/startup_stm32n657x0hxq_fsbl.s
OVERLAYS := main msp event app $(CN2_OVERLAYS)
GENERATED := $(BUILD_PREFIX)generated
OBJ := $(BUILD_PREFIX)obj
OBJECTS := $(BUILD_PREFIX)dual_ranging.o $(addprefix $(GENERATED)/,$(addsuffix .o,$(OVERLAYS))) \
 $(addprefix $(OBJ)/,$(SHARED:.c=.o) $(STARTUP:.s=.o))
LINKER := $(ROOT)/platform/FSBL/STM32N657X0HXQ.ld

.PHONY: all
all: $(TARGET).elf $(TARGET).bin

$(TARGET).elf: $(OBJECTS) $(LINKER) $(BUILD_MAKEFILES)
	$(CC) $(CPU) -o $@ $(OBJECTS) -T$(LINKER) --specs=nosys.specs --specs=nano.specs \
	 -Wl,-Map=$(TARGET).map -Wl,--gc-sections -Wl,--no-warn-rwx-segments \
	 -Wl,--cmse-implib -Wl,--out-implib=$(TARGET)_secure_nsclib.o -static -Wl,--start-group -lc -lm -Wl,--end-group
	$(SIZE) $@

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(OBJ)/%.o: $(ROOT)/%.c $(BUILD_MAKEFILES)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJ)/%.o: $(ROOT)/%.s $(BUILD_MAKEFILES)
	@mkdir -p $(@D)
	$(CC) $(CPU) -x assembler-with-cpp -MMD -MP -c $< -o $@

$(GENERATED)/main.c: $(ROOT)/$(CORE)/Src/main.c
$(GENERATED)/msp.c: $(ROOT)/$(CORE)/Src/stm32n6xx_hal_msp.c
$(GENERATED)/event.c: $(ROOT)/interface/platform/platform_utils.c
$(GENERATED)/app.c: $(ROOT)/app/ranging_multi_i3c/vl53l9_app.c
$(GENERATED)/hal_i3c.c: $(ROOT)/$(HAL)/Src/stm32n6xx_hal_i3c.c
$(addprefix $(GENERATED)/,$(addsuffix .c,$(OVERLAYS))): $(GENERATED)/%.c: overlay.py $(BUILD_MAKEFILES)
	$(PYTHON) -B overlay.py $* $@ --i3c2-route $(I3C2_ROUTE)

$(BUILD_PREFIX)dual_ranging.o: dual_ranging.c $(BUILD_MAKEFILES)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(GENERATED)/%.o: $(GENERATED)/%.c $(BUILD_MAKEFILES)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(OBJECTS:.o=.d)
