I3C2_ROUTE ?= cn6
OUTPUT_ROOT ?= .
BUILD_PREFIX := $(patsubst %/,%,$(filter-out .,$(OUTPUT_ROOT)))
BUILD_PREFIX := $(addsuffix /,$(BUILD_PREFIX))

ifeq ($(I3C2_ROUTE),cn2)
CN2_TIMING_PROFILE ?= safe
CN2_GPIO_SPEED ?= high
CN2_AP_CLK_HZ ?= 12500000

ifneq ($(CN2_TIMING_PROFILE),safe)
ifneq ($(CN2_TIMING_PROFILE),fast)
$(error CN2_TIMING_PROFILE must be safe or fast)
endif
endif
ifeq ($(CN2_GPIO_SPEED),high)
CN2_SPEED_DEFINE := GPIO_SPEED_FREQ_HIGH
else ifeq ($(CN2_GPIO_SPEED),medium)
CN2_SPEED_DEFINE := GPIO_SPEED_FREQ_MEDIUM
else
$(error CN2_GPIO_SPEED must be high or medium)
endif
ifneq ($(CN2_AP_CLK_HZ),12500000)
ifneq ($(CN2_AP_CLK_HZ),10000000)
$(error CN2_AP_CLK_HZ must be 12500000 or 10000000)
endif
endif

BUILD_PREFIX := $(BUILD_PREFIX)cn2/$(CN2_TIMING_PROFILE)-$(CN2_GPIO_SPEED)-$(CN2_AP_CLK_HZ)/
ROUTE_DEFINES := -DDUAL_I3C2_CN2 -DCN2_GPIO_SPEED=$(CN2_SPEED_DEFINE) -DCN2_AP_CLK_HZ=$(CN2_AP_CLK_HZ)U
ifeq ($(CN2_TIMING_PROFILE),fast)
ROUTE_DEFINES += -DCN2_FAST_TIMING
endif
CN2_HAL_SOURCE := platform/Drivers/STM32N6xx_HAL_Driver/Src/stm32n6xx_hal_i3c.c
CN2_SOURCE := platform/FSBL/ranging_multi_i3c_cn6_arduino/dual_cn2.c
CN2_OVERLAYS := hal_i3c
else ifneq ($(I3C2_ROUTE),cn6)
$(error I3C2_ROUTE must be cn6 or cn2)
endif

BUILD_MAKEFILES := Makefile $(DUAL)/route.mk
