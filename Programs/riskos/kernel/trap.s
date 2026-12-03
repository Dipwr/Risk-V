.section .bss
.align 4
.global g_kernel_ctx
g_kernel_ctx:
	.space 64 /* ra, sp, gp, tp, s0..s11 (16 * 4 bytes) */

.section .text
.align 2
.global trap_entry
.type trap_entry, @function
trap_entry:
	csrrw sp, mscratch, sp
	bnez  sp, .Lfrom_user

	/* Trapped from kernel mode: restore kernel sp and allocate 160-byte TrapFrame */
	csrrw sp, mscratch, sp
	addi  sp, sp, -160
	sw    t0, 20(sp)
	sw    zero, 144(sp)    /* from_user = 0 */
	addi  t0, sp, 160
	sw    t0, 8(sp)        /* original sp */
	j     .Lsave_rest

.Lfrom_user:
	/* sp is _kernel_stack_top; mscratch holds user sp */
	addi  sp, sp, -160
	sw    t0, 20(sp)
	li    t0, 1
	sw    t0, 144(sp)      /* from_user = 1 */
	csrr  t0, mscratch
	sw    t0, 8(sp)        /* original user sp */
	csrw  mscratch, zero   /* now executing in kernel mode */

.Lsave_rest:
	sw    zero, 0(sp)
	sw    ra, 4(sp)
	sw    gp, 12(sp)
	sw    tp, 16(sp)
	sw    t1, 24(sp)
	sw    t2, 28(sp)
	sw    s0, 32(sp)
	sw    s1, 36(sp)
	sw    a0, 40(sp)
	sw    a1, 44(sp)
	sw    a2, 48(sp)
	sw    a3, 52(sp)
	sw    a4, 56(sp)
	sw    a5, 60(sp)
	sw    a6, 64(sp)
	sw    a7, 68(sp)
	sw    s2, 72(sp)
	sw    s3, 76(sp)
	sw    s4, 80(sp)
	sw    s5, 84(sp)
	sw    s6, 88(sp)
	sw    s7, 92(sp)
	sw    s8, 96(sp)
	sw    s9, 100(sp)
	sw    s10, 104(sp)
	sw    s11, 108(sp)
	sw    t3, 112(sp)
	sw    t4, 116(sp)
	sw    t5, 120(sp)
	sw    t6, 124(sp)

	csrr  t0, mepc
	sw    t0, 128(sp)
	csrr  t0, mcause
	sw    t0, 132(sp)
	csrr  t0, mtval
	sw    t0, 136(sp)
	csrr  t0, mstatus
	sw    t0, 140(sp)

	.option push
	.option norelax
	la    gp, __global_pointer$
	.option pop

	mv    a0, sp
	call  trap_dispatch

	lw    t0, 128(sp)
	csrw  mepc, t0
	lw    t0, 140(sp)
	csrw  mstatus, t0

	lw    t0, 144(sp)
	beqz  t0, .Lrestore_regs
	addi  t0, sp, 160
	csrw  mscratch, t0

.Lrestore_regs:
	lw    ra, 4(sp)
	lw    gp, 12(sp)
	lw    tp, 16(sp)
	lw    t0, 20(sp)
	lw    t1, 24(sp)
	lw    t2, 28(sp)
	lw    s0, 32(sp)
	lw    s1, 36(sp)
	lw    a0, 40(sp)
	lw    a1, 44(sp)
	lw    a2, 48(sp)
	lw    a3, 52(sp)
	lw    a4, 56(sp)
	lw    a5, 60(sp)
	lw    a6, 64(sp)
	lw    a7, 68(sp)
	lw    s2, 72(sp)
	lw    s3, 76(sp)
	lw    s4, 80(sp)
	lw    s5, 84(sp)
	lw    s6, 88(sp)
	lw    s7, 92(sp)
	lw    s8, 96(sp)
	lw    s9, 100(sp)
	lw    s10, 104(sp)
	lw    s11, 108(sp)
	lw    t3, 112(sp)
	lw    t4, 116(sp)
	lw    t5, 120(sp)
	lw    t6, 124(sp)
	lw    sp, 8(sp)
	mret

/* int user_enter(uint32_t entry, uint32_t user_sp, int argc, char **argv) */
.global user_enter
.type user_enter, @function
user_enter:
	la    t0, g_kernel_ctx
	sw    ra, 0(t0)
	sw    sp, 4(t0)
	sw    gp, 8(t0)
	sw    tp, 12(t0)
	sw    s0, 16(t0)
	sw    s1, 20(t0)
	sw    s2, 24(t0)
	sw    s3, 28(t0)
	sw    s4, 32(t0)
	sw    s5, 36(t0)
	sw    s6, 40(t0)
	sw    s7, 44(t0)
	sw    s8, 48(t0)
	sw    s9, 52(t0)
	sw    s10, 56(t0)
	sw    s11, 60(t0)

	/* Disable MIE while setting up mstatus/mepc/mscratch */
	csrci mstatus, 8

	la    t0, g_in_user_mode
	li    t1, 1
	sw    t1, 0(t0)

	csrw  mscratch, sp

	csrw  mepc, a0
	li    t0, 0x1880       /* MPP=3 (M-mode), MPIE=1 */
	csrw  mstatus, t0

	mv    sp, a1           /* user_sp */
	mv    a0, a2           /* argc */
	mv    a1, a3           /* argv */
	mret

/* void user_abort_to_kernel(int exit_code) __attribute__((noreturn)) */
.global user_abort_to_kernel
.type user_abort_to_kernel, @function
user_abort_to_kernel:
	csrw  mscratch, zero
	la    t0, g_in_user_mode
	sw    zero, 0(t0)

	la    t0, g_kernel_ctx
	lw    ra, 0(t0)
	lw    sp, 4(t0)
	lw    gp, 8(t0)
	lw    tp, 12(t0)
	lw    s0, 16(t0)
	lw    s1, 20(t0)
	lw    s2, 24(t0)
	lw    s3, 28(t0)
	lw    s4, 32(t0)
	lw    s5, 36(t0)
	lw    s6, 40(t0)
	lw    s7, 44(t0)
	lw    s8, 48(t0)
	lw    s9, 52(t0)
	lw    s10, 56(t0)
	lw    s11, 60(t0)

	/* Re-enable MIE before returning to kernel caller */
	csrsi mstatus, 8
	ret
