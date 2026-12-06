/* Secure ST-LINK RAM image. All region ends are exclusive. */
ENTRY(Reset_Handler)

MEMORY
{
    ETH_DATA (rw) : ORIGIN = 0x34064000, LENGTH = 0x1E000
    HISTORY (rw)  : ORIGIN = 0x34082000, LENGTH = 0x36000
    WEIGHTS (r)   : ORIGIN = 0x340B8000, LENGTH = 0x16000
    ETH_DESC (rw) : ORIGIN = 0x340CE000, LENGTH = 0x2000
    STACK   (rw)  : ORIGIN = 0x340D0000, LENGTH = 0x30000
    HEAP    (rw)  : ORIGIN = 0x34108000, LENGTH = 0x78000
    IMAGE   (xrw) : ORIGIN = 0x34180400, LENGTH = 0x69900
    TOF_POOL (rw) : ORIGIN = 0x341E9D00, LENGTH = 0x16300
    ACT     (rw)  : ORIGIN = 0x34200000, LENGTH = 0x1C0000
}

_sstack = ORIGIN(STACK);
_estack = ORIGIN(STACK) + LENGTH(STACK);
__activation_start = ORIGIN(ACT);
__activation_end = ORIGIN(ACT) + LENGTH(ACT);
__image_start = ORIGIN(IMAGE);
__image_end = ORIGIN(IMAGE) + LENGTH(IMAGE);

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > IMAGE
    .text :
    {
        *(.text .text.* .glue_7 .glue_7t)
    } > IMAGE
    /* crti.o and crtn.o each contribute both sections. Keep each function
       contiguous so _init does not fall through the _fini prologue. */
    .init : { KEEP(*(.init)) } > IMAGE
    .fini : { KEEP(*(.fini)) } > IMAGE
    .gnu.sgstubs ALIGN(32) :
    {
        *(.gnu.sgstubs*)
        . = ALIGN(32);
    } > IMAGE

    /* Keep every debugger-loaded byte in SRAM2, then copy the initializer to
       the compiler's absolute run address before starting the runtime. */
    .npu_weight_initializer ALIGN(64) :
    {
        __weights_load = .;
        KEEP(*network_atonbuf.AXISRAM1.o(.rodata._mem_pool_AXISRAM1_network))
        . = ALIGN(64);
    } > IMAGE
    .npu_weights (NOLOAD) :
    {
        __weights_start = .;
        . = . + SIZEOF(.npu_weight_initializer);
        __weights_end = .;
    } > WEIGHTS

    .rodata : { *(.rodata .rodata.*) } > IMAGE
    .ARM.extab : { *(.ARM.extab*) } > IMAGE
    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
    } > IMAGE
    .preinit_array :
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > IMAGE
    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > IMAGE
    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*))) KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > IMAGE

    .data :
    {
        . = ALIGN(4);
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > IMAGE
    _sidata = LOADADDR(.data);

    .bss (NOLOAD) :
    {
        . = ALIGN(8);
        _sbss = .;
        *(.bss .bss.*) *(COMMON)
        . = ALIGN(8);
        _ebss = .;
        PROVIDE(end = .);
        PROVIDE(_end = .);
    } > IMAGE

    .live_history (NOLOAD) : { KEEP(*(.live_history)) } > HISTORY
    .tof_float_pool (NOLOAD) : { KEEP(*(.tof_float_pool)) } > TOF_POOL

    .eth_desc (NOLOAD) :
    {
        __eth_desc_start = .;
        KEEP(*(.eth_desc*))
        . = ALIGN(32);
        __eth_desc_end = .;
    } > ETH_DESC
    __eth_desc_limit = ORIGIN(ETH_DESC) + LENGTH(ETH_DESC);

    .eth_data (NOLOAD) :
    {
        __eth_data_start = .;
        KEEP(*(.eth_data*))
        . = ALIGN(32);
        __eth_data_end = .;
    } > ETH_DATA
    __eth_data_limit = ORIGIN(ETH_DATA) + LENGTH(ETH_DATA);

    .tof_heap (NOLOAD) :
    {
        __heap_start = .;
        . = . + LENGTH(HEAP);
        __heap_limit = .;
    } > HEAP
    .stack (NOLOAD) : { . = . + LENGTH(STACK); } > STACK

    ASSERT(ADDR(.isr_vector) == 0x34180400, "FSBL RAM vector address changed")
    ASSERT(__weights_load == _mem_pool_AXISRAM1_network, "Wrong ATON weight initializer symbol address")
    ASSERT(SIZEOF(.npu_weights) > 0, "Missing ATON initializer")
    ASSERT(__weights_end <= __eth_desc_start, "Weights collide with Ethernet descriptors")
    ASSERT(ADDR(.live_history) + SIZEOF(.live_history) <= __weights_start, "History collides with weights")
    ASSERT(__eth_desc_end <= __eth_desc_limit && __eth_desc_limit <= _sstack, "ETH descriptors overflow")
    ASSERT(__eth_data_end <= __eth_data_limit && __eth_data_limit <= ADDR(.live_history), "ETH data overflow")
    ASSERT(((__eth_desc_start | __eth_desc_limit | __eth_data_start | __eth_data_limit) & 31) == 0,
           "Ethernet MPU/cache line alignment")
    ASSERT(__heap_limit <= __image_start && __heap_start >= 0x34108000, "Heap crosses boot or load image")
    ASSERT(_ebss <= ORIGIN(TOF_POOL), "Image collides with ToF float buffer pool")
    ASSERT(ORIGIN(TOF_POOL) + LENGTH(TOF_POOL) <= __activation_start, "ToF pool collides with NPU arena")

    .ARM.attributes 0 : { *(.ARM.attributes) }
}
