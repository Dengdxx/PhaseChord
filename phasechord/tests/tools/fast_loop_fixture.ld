/* 测试专用：Flash 与 SRAM 相距超过 Thumb BL 范围，强制链接器生成远跳 thunk。 */
ENTRY(G431_IO_HandleAdcIrq)
MEMORY
{
  FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 124K
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 32K
}
SECTIONS
{
  .isr_vector : { KEEP(*(.isr_vector)) } > FLASH
  .text : { *(.text*) } > FLASH
  .rodata : { *(.rodata*) } > FLASH
  .ARM.exidx : { *(.ARM.exidx*) } > FLASH
  .data : { *(.RamFunc*) *(.data*) } > RAM AT> FLASH
  .bss : { *(.bss*) *(COMMON) } > RAM
}
