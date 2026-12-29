/* Merges the sections of a loadable module, which would otherwise be one per function. Used with ld -r. */
SECTIONS
{
  .text : { *(.text .text.* .gnu.linkonce.t.*) }
  .rodata : { *(.rodata .rodata.* .gnu.linkonce.r.*) }
  .data : { *(.data .data.* .gnu.linkonce.d.*) }
  .init_array : { KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*))) KEEP(*(.init_array)) }
  .fini_array : { KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*))) KEEP(*(.fini_array)) }
  .ctors : { KEEP(*(SORT(.ctors.*))) KEEP(*(.ctors)) }
  .dtors : { KEEP(*(SORT(.dtors.*))) KEEP(*(.dtors)) }
  .bss : { *(.bss .bss.* .gnu.linkonce.b.* COMMON) }
  /DISCARD/ : { *(.eh_frame) *(.gcc_except_table*) *(.comment) *(.note*) *(.debug*) }
}
