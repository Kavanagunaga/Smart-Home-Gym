# Isolated dual CN6 + Arduino Ethernet target. All objects and overlays stay here.
ROOT := $(abspath ../../..)
DUAL := $(ROOT)/platform/FSBL/ranging_multi_i3c_cn6_arduino
CN2_I3C1_SDR_5MHZ ?= 0
ifeq ($(CN2_I3C1_SDR_5MHZ),1)
CN2_TIMING_PROFILE ?= fast
else ifneq ($(CN2_I3C1_SDR_5MHZ),0)
$(error CN2_I3C1_SDR_5MHZ must be 0 or 1)
endif
include $(DUAL)/route.mk
CN2_SDR_12_5MHZ ?= 0
CN2_DUAL_SDR_5MHZ ?= 0
ifeq ($(CN2_DUAL_SDR_5MHZ),1)
ifneq ($(I3C2_ROUTE):$(CN2_TIMING_PROFILE):$(CN2_I3C1_SDR_5MHZ):$(CN2_SDR_12_5MHZ),cn2:safe:0:0)
$(error CN2_DUAL_SDR_5MHZ=1 requires I3C2_ROUTE=cn2, CN2_TIMING_PROFILE=safe and both other bench flags disabled)
endif
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-dual-sdr-5mhz/
SDR_OVERLAY_OPTION := --cn2-dual-sdr-5mhz
else ifneq ($(CN2_DUAL_SDR_5MHZ),0)
$(error CN2_DUAL_SDR_5MHZ must be 0 or 1)
endif
ifeq ($(CN2_I3C1_SDR_5MHZ),1)
ifneq ($(I3C2_ROUTE):$(CN2_TIMING_PROFILE):$(CN2_SDR_12_5MHZ),cn2:fast:0)
$(error CN2_I3C1_SDR_5MHZ=1 requires I3C2_ROUTE=cn2, CN2_TIMING_PROFILE=fast and CN2_SDR_12_5MHZ=0)
endif
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-i3c1-sdr-5mhz/
SDR_OVERLAY_OPTION := --cn2-i3c1-sdr-5mhz
endif
ifeq ($(CN2_SDR_12_5MHZ),1)
ifneq ($(I3C2_ROUTE),cn2)
$(error CN2_SDR_12_5MHZ=1 requires I3C2_ROUTE=cn2)
endif
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-sdr-12_5mhz/
SDR_OVERLAY_OPTION := --cn2-sdr-12-5mhz
else ifneq ($(CN2_SDR_12_5MHZ),0)
$(error CN2_SDR_12_5MHZ must be 0 or 1)
endif
VARIANT := $(ROOT)/platform/FSBL/eth_e3
E2 := $(ROOT)/platform/FSBL/eth_e2
E1 := $(ROOT)/platform/FSBL/eth_vis
TOOLCHAIN_DIR ?= $(HOME)/.local/share/stm32cube/bundles/gnu-tools-for-stm32/14.3.1+st.2/bin
CC := $(TOOLCHAIN_DIR)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN_DIR)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN_DIR)/arm-none-eabi-size
TARGET := $(BUILD_PREFIX)vl53l9-nucleo-n657_dual_ETH_VIS$(if $(CN2_SOURCE),_cn2)
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DCONFIG_HW_STEVAL_CAM -DCONFIG_HW_X_NUCLEO_ARD -DCONF_SHARED_I3C_BUS=0 -DUSE_NUCLEO_64 -DCONFIG_ETH_VIS_E3 -DVL53L9_TRANSFORM_LIGHT=1 $(ROUTE_DEFINES)
INCLUDES := -I. -I$(DUAL) -I$(VARIANT)/Inc -I$(E2)/Inc -I$(E1)/Core/Inc -I$(E1)/Inc -I$(E1)/Drivers/STM32N6xx_HAL_Driver/Inc \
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
TRANSFORM := $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/src/vl53l9_transform.c
PLATFORM := $(ROOT)/interface/vl53l9/vl53l9_platform.c
CORE := $(filter-out $(ROOT)/platform/FSBL/Core/Src/main.c $(ROOT)/platform/FSBL/Core/Src/stm32n6xx_hal_msp.c,$(wildcard $(ROOT)/platform/FSBL/Core/Src/*.c))
HAL := $(filter-out $(addprefix $(ROOT)/,$(CN2_HAL_SOURCE)),$(wildcard $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Src/*.c))
TOF := $(wildcard $(ROOT)/interface/platform/*.c) $(wildcard $(ROOT)/interface/vl53l9/*.c) \
 $(wildcard $(ROOT)/drivers/vl53l9/*.c) $(wildcard $(ROOT)/app/vl53l9_app_common/*.c) \
 $(wildcard $(ROOT)/app/vl53l9_utils/*.c) \
 $(wildcard $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/src/*.c) \
 $(wildcard $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/src/*.c)
NETWORK := $(E1)/Src/eth_memory.c $(E1)/Src/eth_e1_identity.c \
 $(addprefix $(E2)/Src/,depth_protocol.c eth_e2_console.c eth_board_e2.c)
C_SOURCES := $(patsubst $(ROOT)/%,%,$(CORE) $(HAL) $(filter-out $(TRANSFORM) $(PLATFORM) $(ROOT)/interface/platform/platform_utils.c,$(TOF)) $(NETWORK) \
 $(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo/stm32n6xx_nucleo.c \
 $(wildcard $(E1)/Drivers/STM32N6xx_HAL_Driver/Src/*.c) $(E1)/Drivers/lan8742/lan8742.c \
 $(wildcard $(E1)/Middlewares/lwip/src/core/*.c) \
 $(wildcard $(E1)/Middlewares/lwip/src/core/ipv4/*.c) $(E1)/Middlewares/lwip/src/netif/ethernet.c)
ASM_SOURCE := platform/FSBL/Core/Startup/startup_stm32n657x0hxq_fsbl.s
OVERLAYS := main msp app ranging event platform transform adapter wire $(CN2_OVERLAYS)
GENERATED := $(BUILD_PREFIX)generated
OBJ := $(BUILD_PREFIX)obj
C_SOURCES += $(CN2_SOURCE)
OBJECTS := $(BUILD_PREFIX)eth_dual.o $(addprefix $(GENERATED)/,$(addsuffix .o,$(OVERLAYS))) \
 $(addprefix $(OBJ)/,$(C_SOURCES:.c=.o) $(ASM_SOURCE:.s=.o))
LINKER := $(E1)/STM32N657X0HXQ_eth.ld
.PHONY: all clean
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
PYTHON ?= python3
CORE_SRC := $(ROOT)/platform/FSBL/Core/Src
$(GENERATED)/main.c: $(CORE_SRC)/main.c
$(GENERATED)/msp.c: $(CORE_SRC)/stm32n6xx_hal_msp.c
$(GENERATED)/app.c: $(ROOT)/app/ranging_multi_i3c/vl53l9_app.c
$(GENERATED)/ranging.c: $(DUAL)/dual_ranging.c
$(GENERATED)/event.c: $(ROOT)/interface/platform/platform_utils.c
$(GENERATED)/platform.c: $(PLATFORM)
$(GENERATED)/transform.c: $(TRANSFORM)
$(GENERATED)/adapter.c: $(E2)/Src/ethernetif_e2.c
$(GENERATED)/wire.c: $(VARIANT)/Src/e3_wire.c
$(GENERATED)/hal_i3c.c: $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_i3c.c
$(addprefix $(GENERATED)/,$(addsuffix .c,$(OVERLAYS))): $(GENERATED)/%.c: overlay.py $(BUILD_MAKEFILES) $(DUAL)/overlay.py $(VARIANT)/overlay.py
	$(PYTHON) -B overlay.py $* $@ --i3c2-route $(I3C2_ROUTE) $(SDR_OVERLAY_OPTION)
$(BUILD_PREFIX)eth_dual.o: eth_dual.c $(BUILD_MAKEFILES)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@
$(GENERATED)/%.o: $(GENERATED)/%.c $(BUILD_MAKEFILES)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@
clean:
	$(RM) $(OBJECTS) $(OBJECTS:.o=.d) $(OBJECTS:.o=.su) $(TARGET).elf $(TARGET).bin $(TARGET).map $(TARGET)_secure_nsclib.o
-include $(OBJECTS:.o=.d)
