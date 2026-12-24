/* Entry of the wake program.  The boot ROM calls 0x8000 in ARM state with its own stack; we return with bx lr.
 * The first words only clear stale instruction lines of a program that was here before; no other state is changed. */
	.syntax unified
	.arm
	.section .text.start, "ax", %progbits
	.global _start
_start:
	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0           /* ICIALLU */
	mcr	p15, 0, r0, c7, c5, 6           /* BPIALL */
	mcr	p15, 0, r0, c7, c10, 4          /* DSB */
	mcr	p15, 0, r0, c7, c5, 4           /* ISB */
	nop
	nop
	b	1f
	.word	0x4c454653                      /* "SFEL": the PC program checks it before the upload */
	.word	1                               /* version of the request block */
1:	push	{r4, lr}
	bl	fel_main
	dsb
	pop	{r4, lr}
	bx	lr
