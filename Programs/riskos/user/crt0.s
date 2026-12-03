.section .rkex_hdr, "a"
.align 2
	.word 0x58454B52          /* RKEX_MAGIC */
	.word _start              /* entry */
	.word _rkex_image_size    /* image_size */
	.word _rkex_bss_size      /* bss_size */
	.word 0                   /* flags */
	.word 0                   /* reserved */

.section .text.start
.global _start
.type _start, @function
_start:
	.option push
	.option norelax
	la   gp, __global_pointer$
	.option pop

	call main

	/* Exit via SYS_EXIT (a7 = 0, a0 = return value of main) */
	li   a7, 0
	ecall
1:
	j    1b
