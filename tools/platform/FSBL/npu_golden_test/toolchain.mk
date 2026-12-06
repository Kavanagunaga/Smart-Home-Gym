# Reuse installed STM32Cube bundles or a CubeCLT/Arm GNU toolchain on PATH.
STM32CUBE_BUNDLES ?= $(HOME)/.local/share/stm32cube/bundles
LOCAL_ARM_GCC_BIN := $(STM32CUBE_BUNDLES)/gnu-tools-for-stm32/14.3.1+st.2/bin
TOOLCHAIN_DIR ?= $(or $(ARM_GCC_BIN),$(if $(wildcard $(LOCAL_ARM_GCC_BIN)/arm-none-eabi-gcc*),$(LOCAL_ARM_GCC_BIN)))
ARM_TOOLS := $(if $(strip $(TOOLCHAIN_DIR)),$(TOOLCHAIN_DIR)/)arm-none-eabi-
PYTHON ?= python3
