# Isolated CN2 dual 5 MHz SDR with Neural-ART. Build outputs stay local to this target.
ROOT := $(abspath ../../..)
DUAL := $(ROOT)/platform/FSBL/ranging_multi_i3c_cn6_arduino
BASELINE := $(ROOT)/platform/FSBL/ranging_multi_i3c_cn6_arduino_eth_vis
GOLDEN_TARGET := $(ROOT)/platform/FSBL/npu_golden_test
include $(GOLDEN_TARGET)/toolchain.mk
I3C2_ROUTE ?= cn2
CN2_TIMING_PROFILE ?= safe
OUTPUT_ROOT ?= build
include $(DUAL)/route.mk
ifneq ($(I3C2_ROUTE):$(CN2_TIMING_PROFILE):$(CN2_GPIO_SPEED):$(CN2_AP_CLK_HZ):$(CN2_DAA_MODE):$(CN2_POLL_FRAME_READY):$(CN2_LDD_DIAG),cn2:safe:high:12500000:::)
$(error Stage 2 dual 5 MHz SDR requires CN2 safe timing, high GPIO speed, and 12.5 MHz AP_CLK)
endif
BUILD_PREFIX := $(patsubst %/,%,$(BUILD_PREFIX))-dual-sdr-5mhz/
BUILD_MAKEFILES += $(GOLDEN_TARGET)/toolchain.mk
AI_ROOT ?= $(abspath $(ROOT)/../../../ai)
TRAINING_PYTHON ?= $(or $(wildcard $(AI_ROOT)/training/.venv/bin/python),$(PYTHON))
STEDGEAI_ROOT ?= $(abspath $(ROOT)/../../../tools/stedgeai-core/4.1)
RUN_ROOT ?= $(AI_ROOT)/reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203
MODEL_DIR ?= $(RUN_ROOT)/int8_dryrun/onchip_sram/generated_c
ST_AI := $(STEDGEAI_ROOT)/Middlewares/ST/AI
ATON := $(ST_AI)/Npu/ll_aton
DEVICE := $(ST_AI)/Npu/Devices/STM32N6xx
LIB := $(ST_AI)/Lib/GCC/ARMCortexM55/NetworkRuntime1210_CM55_GCC.a
GENERATED := $(BUILD_PREFIX)generated
VARIANT := $(ROOT)/platform/FSBL/eth_e3
E2 := $(ROOT)/platform/FSBL/eth_e2
E1 := $(ROOT)/platform/FSBL/eth_vis
CC := $(ARM_TOOLS)gcc
SIZE := $(ARM_TOOLS)size
TARGET := $(BUILD_PREFIX)vl53l9-nucleo-n657_dual_ETH_NPU_cn2
CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DCONFIG_HW_STEVAL_CAM -DCONFIG_HW_X_NUCLEO_ARD -DCONF_SHARED_I3C_BUS=0 -DUSE_NUCLEO_64 -DCONFIG_ETH_VIS_E3 -DVL53L9_TRANSFORM_LIGHT=1 $(ROUTE_DEFINES) \
 -DLL_ATON_PLATFORM=LL_ATON_PLAT_STM32N6 -DLL_ATON_OSAL=LL_ATON_OSAL_BARE_METAL \
 -DLL_ATON_RT_MODE=LL_ATON_RT_ASYNC -DLL_ATON_SW_FALLBACK=1 -DLL_ATON_ENABLE_CLOCK_GATING=1 \
 -DLL_ATON_DBG_BUFFER_INFO_EXCLUDED=1
INCLUDES := -I. -I$(BASELINE) -I$(DUAL) -I$(VARIANT)/Inc -I$(E2)/Inc -I$(E1)/Core/Inc -I$(E1)/Inc -I$(E1)/Drivers/STM32N6xx_HAL_Driver/Inc \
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
INCLUDES += -I$(ST_AI)/Inc -I$(ATON) -I$(DEVICE) -I$(GOLDEN_TARGET) -I$(MODEL_DIR) -I$(GENERATED)
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O3 -g -Wall -ffunction-sections -fdata-sections -fstack-usage --specs=nano.specs
TRANSFORM := $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/src/vl53l9_transform.c
TRANSFORM_BUFFERS := $(patsubst $(ROOT)/%,%,$(dir $(TRANSFORM))vl53l9_buffers.c)
PLATFORM := $(ROOT)/interface/vl53l9/vl53l9_platform.c
CORE := $(filter-out $(ROOT)/platform/FSBL/Core/Src/main.c $(ROOT)/platform/FSBL/Core/Src/stm32n6xx_hal_msp.c $(ROOT)/platform/FSBL/Core/Src/sysmem.c,$(wildcard $(ROOT)/platform/FSBL/Core/Src/*.c))
HAL := $(filter-out $(addprefix $(ROOT)/,$(CN2_HAL_SOURCE)),$(wildcard $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver/Src/*.c))
TOF := $(wildcard $(ROOT)/interface/platform/*.c) $(wildcard $(ROOT)/interface/vl53l9/*.c) \
 $(wildcard $(ROOT)/drivers/vl53l9/*.c) $(wildcard $(ROOT)/app/vl53l9_app_common/*.c) \
 $(wildcard $(ROOT)/app/vl53l9_utils/*.c) \
 $(wildcard $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-algos/src/*.c) \
 $(wildcard $(ROOT)/lib/transform/vl53l9-transform-c/vl53l9-transform-c-lib/src/*.c)
NETWORK := $(E1)/Src/eth_e1_identity.c \
 $(addprefix $(E2)/Src/,depth_protocol.c eth_e2_console.c)
C_SOURCES := $(patsubst $(ROOT)/%,%,$(CORE) $(HAL) $(filter-out $(TRANSFORM) $(PLATFORM) $(ROOT)/interface/platform/platform_utils.c,$(TOF)) $(NETWORK) \
 $(ROOT)/platform/Drivers/BSP/STM32N6xx_Nucleo/stm32n6xx_nucleo.c \
 $(wildcard $(E1)/Drivers/STM32N6xx_HAL_Driver/Src/*.c) $(E1)/Drivers/lan8742/lan8742.c \
 $(wildcard $(E1)/Middlewares/lwip/src/core/*.c) \
 $(wildcard $(E1)/Middlewares/lwip/src/core/ipv4/*.c) $(E1)/Middlewares/lwip/src/netif/ethernet.c)
ASM_SOURCE := platform/FSBL/Core/Startup/startup_stm32n657x0hxq_fsbl.s
OVERLAYS := main msp app ranging event platform transform adapter wire eth_dual eth_board eth_memory $(CN2_OVERLAYS)
OBJ := $(BUILD_PREFIX)obj
C_SOURCES += $(CN2_SOURCE)
OBJECTS := $(addprefix $(GENERATED)/,$(addsuffix .o,$(OVERLAYS))) \
 $(addprefix $(OBJ)/,$(C_SOURCES:.c=.o) $(ASM_SOURCE:.s=.o))
LINKER := live_npu.ld
NPU_OBJ := $(BUILD_PREFIX)npu
ATON_NAMES := ll_aton ll_aton_cipher ll_aton_lib ll_aton_lib_sw_operators ll_aton_runtime \
 ll_aton_stai_internal ll_aton_util ll_sw_float ll_sw_integer ecloader
MODEL_NAMES := network stai_network network_atonbuf.AXISRAM1
OBJECTS += $(addprefix $(NPU_OBJ)/,$(addsuffix .o,$(ATON_NAMES) $(MODEL_NAMES) mcu_cache npu_memory live_heap npu_live live_preprocess live_reps))

.PHONY: all verify test run
all: $(TARGET).elf
verify: $(TARGET).elf
	"$(SIZE)" -B "$(TARGET).elf"
	$(PYTHON) -B verify_layout.py --objdump "$(ARM_TOOLS)objdump" \
		--nm "$(ARM_TOOLS)nm" --elf "$(TARGET).elf" --map "$(TARGET).map" \
		--report "$(MODEL_DIR)/network_generate_report.txt"
test:
	$(TRAINING_PYTHON) -B test_preprocess.py "$(RUN_ROOT)/int8_dryrun/golden_vector"
	$(TRAINING_PYTHON) -B test_reps.py
run: verify
	$(PYTHON) -B run_live.py --elf "$(TARGET).elf" $(RUN_ARGS)

$(TARGET).elf: $(OBJECTS) $(LINKER) $(BUILD_MAKEFILES) $(LIB)
	"$(CC)" $(CPU) -o "$@" $(OBJECTS) -T$(LINKER) --specs=nosys.specs --specs=nano.specs \
		-Wl,-Map=$(TARGET).map -Wl,--gc-sections -Wl,--no-warn-rwx-segments -static \
		-Wl,--start-group "$(LIB)" -lc -lm -Wl,--end-group

$(OBJ)/%.o: $(ROOT)/%.c $(BUILD_MAKEFILES)
	@mkdir -p "$(@D)"
	"$(CC)" $(CFLAGS) -MMD -MP -c "$<" -o "$@"
$(OBJ)/%.o: $(ROOT)/%.s $(BUILD_MAKEFILES)
	@mkdir -p "$(@D)"
	"$(CC)" $(CPU) -x assembler-with-cpp -MMD -MP -c "$<" -o "$@"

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
$(GENERATED)/eth_dual.c: $(BASELINE)/eth_dual.c
$(GENERATED)/eth_board.c: $(E2)/Src/eth_board_e2.c
$(GENERATED)/eth_memory.c: $(E1)/Src/eth_memory.c
$(addprefix $(GENERATED)/,$(addsuffix .c,$(OVERLAYS))): $(GENERATED)/%.c: overlay.py $(BUILD_MAKEFILES) $(BASELINE)/overlay.py $(DUAL)/overlay.py $(VARIANT)/overlay.py
	$(PYTHON) -B overlay.py $* "$@"

$(GENERATED)/%.o: $(GENERATED)/%.c $(BUILD_MAKEFILES)
	"$(CC)" $(CFLAGS) -MMD -MP -c "$<" -o "$@"
$(GENERATED)/network_contract.h: $(RUN_ROOT)/manifest_snapshot.json $(RUN_ROOT)/run.json overlay.py
	$(PYTHON) -B overlay.py contract "$@" --manifest "$(RUN_ROOT)/manifest_snapshot.json" --run "$(RUN_ROOT)/run.json"
$(NPU_OBJ)/npu_live.o: $(GENERATED)/network_contract.h
$(NPU_OBJ)/live_preprocess.o: CFLAGS += -ffp-contract=off
$(NPU_OBJ)/live_reps.o: CFLAGS += -Os
$(OBJ)/$(TRANSFORM_BUFFERS:.c=.o): CFLAGS += -Dmalloc=live_tof_buffer_malloc \
 -Drealloc=live_tof_buffer_realloc -Dfree=live_tof_buffer_free

vpath %.c $(ATON) $(DEVICE) $(MODEL_DIR) $(GOLDEN_TARGET)
$(NPU_OBJ)/%.o: %.c $(BUILD_MAKEFILES)
	@mkdir -p "$(@D)"
	"$(CC)" $(CFLAGS) -MMD -MP -c "$<" -o "$@"

-include $(OBJECTS:.o=.d)
