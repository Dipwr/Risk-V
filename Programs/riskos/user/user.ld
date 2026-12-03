OUTPUT_ARCH("riscv")
ENTRY(_start)

MEMORY
{
	/* User Program Arena: 0x00030000 - 0x0003DFFF (56 KB total; leave top 4 KB+ for stack) */
	USER_RAM (rwx) : ORIGIN = 0x00030000, LENGTH = 52K
}

SECTIONS
{
	. = 0x00030000;

	.rkex_hdr : {
		KEEP(*(.rkex_hdr))
	} > USER_RAM

	.text : {
		. = ALIGN(4);
		*(.text.start)
		*(.text*)
		*(.rodata*)
		*(.srodata*)
		. = ALIGN(4);
	} > USER_RAM

	.data : {
		. = ALIGN(4);
		*(.data*)
		*(.sdata*)
		. = ALIGN(4);
	} > USER_RAM

	_rkex_image_end = .;
	_rkex_image_size = _rkex_image_end - ORIGIN(USER_RAM);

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
	} > USER_RAM

	_rkex_bss_size = __bss_end - __bss_start;
}
