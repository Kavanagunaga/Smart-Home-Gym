/*
******************************************************************************
**
** @file        : STM32N657X0HxQ.ld
**
** @author      : GPM Application Team
**
** @brief       : Linker script for STM32N657X0HxQ Device from STM32N6 series
**
**                Set heap size, stack size and stack location according
**                to application requirements.
**
**                Set memory bank area and size if external memory is used
**
**  Target      : STMicroelectronics STM32
**
**  Distribution: The file is distributed as is, without any warranty
**                of any kind.
**
******************************************************************************
** @attention
**
** Copyright (c) 2026 STMicroelectronics.
** All rights reserved.
**
** This software is licensed under terms that can be found in the LICENSE file
** in the root directory of this software component.
** If no LICENSE file comes with this software, it is provided AS-IS.
**
******************************************************************************
*/

/* Entry Point */
ENTRY(Reset_Handler)

/* Highest address of the user mode stack */
_estack = ORIGIN(AXISRAM1_S) + LENGTH(AXISRAM1_S);
_sstack = _estack - _Min_Stack_Size;

_Min_Heap_Size = 0xC8000; /* required amount of heap  */
_Min_Stack_Size = 0x30000; /* required amount of stack */

/* Memories definition */
/* Software                       -> AXISRAM2_S (= second half of SRAM2), so it can be run by the bootrom/fsbl */
/* Dump buffer and overlay (32MB) -> PSRAM */
MEMORY
{
  AXISRAM1_S (xrw)        : ORIGIN = 0x34000000, LENGTH = 1024K
  AXISRAM2_S  (xrw)       : ORIGIN = 0x34180400, LENGTH = 511K
  AXISRAMx_S  (xrw)       : ORIGIN = 0x34200000, LENGTH = 1024K /* Preserve low heap, reserve a separate Ethernet island. */
  ETH_DESC (rw)          : ORIGIN = 0x34300000, LENGTH = 8K
  ETH_DATA (rw)          : ORIGIN = 0x34302000, LENGTH = 120K
  AXISRAM_TAIL (rw)      : ORIGIN = 0x34320000, LENGTH = 640K
}

/* Sections */
SECTIONS
{
  /* The startup code into "RAM" Ram type memory */
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector)) /* Startup code */
    . = ALIGN(4);
  } >AXISRAM2_S

  /* The program code and other data into "RAM" Ram type memory */
  .text :
  {
    . = ALIGN(4);
    *(.text)           /* .text sections (code) */
    *(.text*)          /* .text* sections (code) */
    *(.glue_7)         /* glue arm to thumb code */
    *(.glue_7t)        /* glue thumb to arm code */
    *(.eh_frame)
    *(.RamFunc)        /* .RamFunc sections */
    *(.RamFunc*)       /* .RamFunc* sections */

    KEEP (*(.init))
    KEEP (*(.fini))

    . = ALIGN(4);
    _etext = .;        /* define a global symbols at end of code */
  } >AXISRAM2_S

  .gnu.sgstubs :
  {
    . = ALIGN(4);
    *(.gnu.sgstubs*)   /* Secure Gateway stubs */
    . = ALIGN(4);
  } >AXISRAM2_S

  /* Constant data into "RAM" Ram type memory */
  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)         /* .rodata sections (constants, strings, etc.) */
    *(.rodata*)        /* .rodata* sections (constants, strings, etc.) */
    . = ALIGN(4);
  } >AXISRAM2_S

  .ARM.extab   : {
    . = ALIGN(4);
    *(.ARM.extab* .gnu.linkonce.armextab.*)
    . = ALIGN(4);
  } >AXISRAM2_S

  .ARM : {
    . = ALIGN(4);
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
    . = ALIGN(4);
  } >AXISRAM2_S

  .preinit_array     :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
    . = ALIGN(4);
  } >AXISRAM2_S

  .init_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
    . = ALIGN(4);
  } >AXISRAM2_S

  .fini_array :
  {
    . = ALIGN(4);
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
    . = ALIGN(4);
  } >AXISRAM2_S

  /* Used by the startup to initialize data */
  _sidata = LOADADDR(.data);

  /* Initialized data sections into "RAM" Ram type memory */
  .data :
  {
    . = ALIGN(4);
    _sdata = .;        /* create a global symbol at data start */
    *(.data)           /* .data sections */
    *(.data*)          /* .data* sections */

    . = ALIGN(4);
    _edata = .;        /* define a global symbol at data end */

  } >AXISRAM2_S

  /* Uninitialized data section into "RAM" Ram type memory */
  . = ALIGN(4);
  .bss :
  {
    /* This is used by the startup in order to initialize the .bss section */
    _sbss = .;         /* define a global symbol at bss start */
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)

    . = ALIGN(4);
    _ebss = .;         /* define a global symbol at bss end */
    __bss_end__ = _ebss;
  } >AXISRAM2_S

  /* stack capacity check (stack lives in AXISRAM1_S, checked via _sstack/MSPLIM) */
  ._user_stack :
  {
    . = ALIGN(8);
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >AXISRAM1_S

  /* heap capacity check */
  ._user_heap :
  {
    . = ALIGN(8);
    PROVIDE ( end = . );
    PROVIDE ( _end = . );
    . = . + _Min_Heap_Size;
    . = ALIGN(8);
  } >AXISRAMx_S

  .eth_desc (NOLOAD) :
  {
    . = ALIGN(32);
    __eth_desc_start = .;
    KEEP(*(.eth_desc*))
    . = ALIGN(32);
    __eth_desc_end = .;
  } >ETH_DESC

  .eth_data (NOLOAD) :
  {
    . = ALIGN(32);
    __eth_data_start = .;
    KEEP(*(.eth_data*))
    . = ALIGN(32);
    __eth_data_end = .;
  } >ETH_DATA

  ASSERT(_end + _Min_Heap_Size <= ORIGIN(ETH_DESC), "ToF heap overlaps Ethernet")
  ASSERT(__eth_desc_end <= ORIGIN(ETH_DESC) + LENGTH(ETH_DESC), "Ethernet descriptors overflow")
  ASSERT(__eth_data_end <= ORIGIN(ETH_DATA) + LENGTH(ETH_DATA), "Ethernet packet memory overflow")
  ASSERT((__eth_desc_start & 31) == 0 && (__eth_desc_end & 31) == 0, "Descriptor alignment")
  ASSERT((__eth_data_start & 31) == 0 && (__eth_data_end & 31) == 0, "Packet alignment")

  /* Remove information from the compiler libraries */
  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
