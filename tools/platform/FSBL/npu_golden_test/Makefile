ROOT := $(abspath ../../..)
AI_ROOT ?= $(abspath $(ROOT)/../../../ai)
STEDGEAI_ROOT ?= $(abspath $(ROOT)/../../../tools/stedgeai-core/4.1)
include toolchain.mk
DRYRUN ?= $(AI_ROOT)/reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203/int8_dryrun
MODEL_DIR ?= $(DRYRUN)/onchip_sram/generated_c
GOLDEN_DIR ?= $(DRYRUN)/golden_vector
BUILD ?= build

CC := $(ARM_TOOLS)gcc
SIZE := $(ARM_TOOLS)size
OBJDUMP := $(ARM_TOOLS)objdump
NM := $(ARM_TOOLS)nm

ST_AI := $(STEDGEAI_ROOT)/Middlewares/ST/AI
ATON := $(ST_AI)/Npu/ll_aton
DEVICE := $(ST_AI)/Npu/Devices/STM32N6xx
HAL := $(ROOT)/platform/Drivers/STM32N6xx_HAL_Driver
CORE := $(ROOT)/platform/FSBL/Core
CMSIS := $(ROOT)/platform/Drivers/CMSIS
LIB := $(ST_AI)/Lib/GCC/ARMCortexM55/NetworkRuntime1210_CM55_GCC.a

CPU := -mcpu=cortex-m55 -mfpu=fpv5-d16 -mfloat-abi=hard -mthumb -mcmse
DEFINES := -DSTM32N657xx -DUSE_HAL_DRIVER -DLL_ATON_PLATFORM=LL_ATON_PLAT_STM32N6 \
 -DLL_ATON_OSAL=LL_ATON_OSAL_BARE_METAL -DLL_ATON_RT_MODE=LL_ATON_RT_ASYNC \
 -DLL_ATON_SW_FALLBACK=1 -DLL_ATON_ENABLE_CLOCK_GATING=1 -DLL_ATON_DBG_BUFFER_INFO_EXCLUDED=1
INCLUDES := -I$(CORE)/Inc -I$(HAL)/Inc -I$(CMSIS)/Include \
 -I$(CMSIS)/Device/ST/STM32N6xx/Include -I$(ST_AI)/Inc -I$(ATON) -I$(DEVICE) \
 -I$(MODEL_DIR) -I$(GOLDEN_DIR)
CFLAGS := $(CPU) $(DEFINES) $(INCLUDES) -std=gnu11 -O2 -g3 -Wall -Wextra \
 -ffunction-sections -fdata-sections --specs=nano.specs

HAL_SOURCES := $(addprefix stm32n6xx_hal_, cortex gpio pwr pwr_ex rcc rcc_ex rif uart uart_ex)
ATON_SOURCES := ll_aton ll_aton_cipher ll_aton_lib ll_aton_lib_sw_operators ll_aton_runtime \
 ll_aton_stai_internal ll_aton_util ll_sw_float ll_sw_integer ecloader
MODEL_SOURCES := network stai_network network_atonbuf.AXISRAM1
OBJECTS := $(addprefix $(BUILD)/,main.o board.o npu_memory.o system_stm32n6xx_fsbl.o syscalls.o startup.o \
 mcu_cache.o stm32n6xx_hal.o $(addsuffix .o,$(HAL_SOURCES) $(ATON_SOURCES) $(MODEL_SOURCES)))

ELF := $(BUILD)/npu_golden_test.elf
MAP := $(BUILD)/npu_golden_test.map

.PHONY: all verify run clean
all: $(ELF)
verify: $(ELF)
	"$(SIZE)" -B $(ELF)
	$(PYTHON) -B verify_layout.py --objdump "$(OBJDUMP)" --nm "$(NM)" --elf "$(ELF)" --map "$(MAP)" \
		--report "$(MODEL_DIR)/network_generate_report.txt"

run: verify
	$(PYTHON) -B run_golden.py --elf "$(ELF)" --vector "$(GOLDEN_DIR)/golden_input_s8.bin" $(RUN_ARGS)

$(ELF): $(OBJECTS) npu_golden_test.ld $(LIB)
	"$(CC)" $(CPU) --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,-Map=$(MAP) \
		-Wl,--no-warn-rwx-segments -u _printf_float -T npu_golden_test.ld $(OBJECTS) "$(LIB)" -lm -o "$@"

$(BUILD):
	mkdir -p "$@"

vpath %.c $(CORE)/Src $(HAL)/Src $(ATON) $(DEVICE) $(MODEL_DIR)

$(BUILD)/%.o: %.c Makefile toolchain.mk | $(BUILD)
	"$(CC)" $(CFLAGS) -MMD -MP -c "$<" -o "$@"

$(BUILD)/startup.o: $(CORE)/Startup/startup_stm32n657x0hxq_fsbl.s Makefile toolchain.mk | $(BUILD)
	"$(CC)" $(CPU) -g3 -x assembler-with-cpp -c "$<" -o "$@"

clean:
	$(RM) $(OBJECTS) $(OBJECTS:.o=.d) "$(ELF)" "$(MAP)"

-include $(OBJECTS:.o=.d)
