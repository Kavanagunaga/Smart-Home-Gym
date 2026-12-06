# Reuse the I3C2 diagnostic build rules with separate sources and outputs.
DIAG_BASE := ../ranging_multi_i3c_d1_i3c2_diag
override TARGET := vl53l9-nucleo-n657_D1_i3c2_diag_10mhz

include $(DIAG_BASE)/Makefile

CFLAGS += -I$(DIAG_BASE)

$(OBJECTS) $(TARGET).elf: $(DIAG_BASE)/Makefile
$(addprefix generated/,$(addsuffix .c,$(OVERLAYS))): $(DIAG_BASE)/overlay.py

diagnostic.c: overlay.py $(DIAG_BASE)/overlay.py $(DIAG_BASE)/diagnostic.c
	$(PYTHON) -B overlay.py diagnostic $@
