/* Reset entry. Core setup (CSR 0xBC0, 0x804, mstatus, table-mode mtvec) is the CH32V30x sequence the X2N dongle
 * firmware uses. CSR 0x804 = 0x0B: hardware register stacking, nesting, 2 preemption bits. The hardware stacks 3
 * levels, which is exactly how many interrupts we have (TIM2 > USBHS > USBFS). */
	.section .init, "ax", @progbits
	.option norvc
	.global _start
_start:
	j	handle_reset

	.section .text.handle_reset, "ax", @progbits
	.option rvc
	.global handle_reset
handle_reset:
	.option push
	.option norelax
	la	gp, __global_pointer$
	.option pop
	la	sp, _estack

	la	a0, _sidata
	la	a1, _sdata
	la	a2, _edata
1:	bgeu	a1, a2, 2f
	lw	t0, 0(a0)
	sw	t0, 0(a1)
	addi	a0, a0, 4
	addi	a1, a1, 4
	j	1b
2:	fence.i				/* some of what was just written is code */
	la	a0, _sbss
	la	a1, _ebss
3:	bgeu	a0, a1, 4f
	sw	zero, 0(a0)
	addi	a0, a0, 4
	j	3b
4:
	li	t0, 0x1f
	csrw	0xbc0, t0
	li	t0, 0x0b
	csrw	0x804, t0
	la	t0, vector_table
	ori	t0, t0, 3
	csrw	mtvec, t0
	li	t0, 0x6088
	csrs	mstatus, t0

	call	system_init
	la	t0, main
	csrw	mepc, t0
	mret
