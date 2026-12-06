# Separate factory CN6 single-sensor image. Reuse the secure FSBL build rules.
DUAL_RULES := ../ranging_multi_i3c_cn6_arduino/Makefile
override TARGET := vl53l9-nucleo-n657_ranging_i3c_cn6
override DEFINES := -DUSE_HAL_DRIVER -DSTM32N657xx -DUSE_NUCLEO_64 -DVL53L9_TRANSFORM_LIGHT=1 -DCONFIG_HW_STEVAL_CAM
override HAL_MODULES := hal hal_cortex hal_dcmipp hal_dma hal_dma_ex hal_exti hal_gpio \
 hal_pwr hal_pwr_ex hal_rcc hal_rcc_ex hal_rif hal_tim hal_tim_ex hal_uart hal_uart_ex
override OVERLAYS := main msp event app hal_i3c
override OBJECTS = cn6_test.o $(addprefix generated/,$(addsuffix .o,$(OVERLAYS))) \
 $(addprefix obj/,$(SHARED:.c=.o) $(STARTUP:.s=.o))

include $(DUAL_RULES)

$(OBJECTS) $(TARGET).elf: $(DUAL_RULES)
generated/app.c: $(ROOT)/app/ranging_i3c/vl53l9_app.c
generated/msp.c: ../ranging_multi_i3c_cn6_arduino/overlay.py
generated/hal_i3c.c: $(ROOT)/$(HAL)/Src/stm32n6xx_hal_i3c.c

cn6_test.o: cn6_test.c Makefile
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@
