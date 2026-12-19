/* 测试专用：拆分 22K DMA-SRAM 与 10K 原生 CCM，与生产区距 Flash 超过 Thumb BL 范围。 */
ENTRY(G431_IO_HandleAdcIrq)
MEMORY
{
  FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 124K
  CCMRAM (rwx) : ORIGIN = 0x10000000, LENGTH = 10K
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 22K
}
SECTIONS
{
  .isr_vector :
  {
    _sisr_vector = .;
    KEEP(*(.isr_vector))
    . = ALIGN(4);
    _eisr_vector = .;
  } > FLASH
  .text : { *(.text*) } > FLASH
  .rodata : { *(.rodata*) } > FLASH
  .ARM.exidx : { *(.ARM.exidx*) } > FLASH
  .ccm_vector (NOLOAD) : ALIGN(512)
  {
    _sccmvec = .;
    . += SIZEOF(.isr_vector);
    . = ALIGN(4);
    _eccmvec = .;
  } > CCMRAM
  .ccmfunc : ALIGN(4)
  {
    . = ALIGN(4);
    *(.ccmfunc*)
    . = ALIGN(4);
  } > CCMRAM AT> FLASH
  _siccmfunc = LOADADDR(.ccmfunc);
  _sccmfunc = ADDR(.ccmfunc);
  _eccmfunc = ADDR(.ccmfunc) + SIZEOF(.ccmfunc);
  .data : { *(.RamFunc*) *(.data*) } > RAM AT> FLASH
  .bss : { *(.bss*) *(COMMON) } > RAM
  ._user_heap_stack (NOLOAD) : { _estack = ORIGIN(RAM) + LENGTH(RAM); } > RAM
}
