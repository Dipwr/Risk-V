.section .text.boot
.global _start
.type _start, @function

_start:
	.option push
	.option norelax
	la   gp, __global_pointer$
	.option pop

	la   sp, _kernel_stack_top

	/* Clear BSS */
	la   t0, __bss_start
	la   t1, __bss_end
1:
	bgeu t0, t1, 2f
	sw   zero, 0(t0)
	addi t0, t0, 4
	j    1b
2:
	/* Ensure kernel mode trap state: mscratch = 0, mtvec = trap_entry */
	csrw mscratch, zero
	la   t0, trap_entry
	csrw mtvec, t0

	call kernel_main

	/* Should never return, but exit cleanly if it does */
	call bsp_exit
3:
	j    3b
