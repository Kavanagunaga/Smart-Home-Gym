# Experimental two-controller D1 target. Objects and images stay in this directory.
TARGET := vl53l9-nucleo-n657_D1_dual_i3c
D1_EXTRA_DEFINES := -DD1_DUAL_I3C
D1_EXTRA_OVERLAYS := msp
D1_CORE_EXCLUDE := stm32n6xx_hal_msp.c
D1_OVERLAY_FLAGS := --dual-i3c

include ../ranging_multi_i3c_d1/Makefile
