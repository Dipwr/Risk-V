OUTPUT_ARCH("riscv")
ENTRY(_start)

MEMORY
{
	/* 184 KB Kernel RAM starting at 0x00002000 (0x00002000 - 0x0002FFFF) */
	RAM_KERNEL (rwx) : ORIGIN = 0x00002000, LENGTH = 184K
}

_user_arena_base = 0x00030000;
_user_arena_end  = 0x0003E000;
_kernel_stack_top = 0x0003FFF0;

SECTIONS
{
	.text : {
		. = ALIGN(4);
		*(.text.boot)
		*(.text*)
		*(.rodata*)
		*(.srodata*)
		. = ALIGN(4);
	} > RAM_KERNEL

	.data : {
		. = ALIGN(4);
		*(.data*)
		*(.sdata*)
		. = ALIGN(4);
	} > RAM_KERNEL

	. = ALIGN(8);
	__global_pointer$ = . + 0x800;

	.bss : {
		. = ALIGN(4);
		__bss_start = .;
		*(.sbss*)
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > RAM_KERNEL

	. = ALIGN(8);
	_end = .;
	PROVIDE(end = .);
}
