SECTIONS
{
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .init_array : { *(.init_array*) }
    .bss : { *(.bss*) *(COMMON) }
}
