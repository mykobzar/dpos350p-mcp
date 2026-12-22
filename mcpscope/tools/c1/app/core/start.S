/* Entry of a takeover app (launcher header v2, flag 1). The launcher calls plugin_init() once, in SVC mode with IRQs
 * enabled, MMU and caches on (stock table at 0x42e38000), from the stock main loop. We never return and never call the
 * stock firmware again (fw/hw_state.md §1). */
	.syntax unified
	.arm

	.equ MODE_FIQ, 0x11
	.equ MODE_IRQ, 0x12
	.equ MODE_SVC, 0x13
	.equ MODE_ABT, 0x17
	.equ MODE_UND, 0x1b
	.equ MODE_SYS, 0x1f
	.equ NOINT,    0xc0            /* I and F masked */

	.section .text.plugin_init, "ax"
	.global plugin_init
plugin_init:
	cpsid	if                      /* stock timer/USB/CSI IRQs must never reach the stock vectors again */
	/* own stacks, one per mode, all inside our BSS */
	msr	cpsr_c, #(MODE_IRQ | NOINT)
	ldr	sp, =__stack_irq_top
	msr	cpsr_c, #(MODE_FIQ | NOINT)
	ldr	sp, =__stack_exc_top
	msr	cpsr_c, #(MODE_ABT | NOINT)
	ldr	sp, =__stack_exc_top
	msr	cpsr_c, #(MODE_UND | NOINT)
	ldr	sp, =__stack_exc_top
	msr	cpsr_c, #(MODE_SYS | NOINT)
	ldr	sp, =__stack_svc_top     /* SYS shares the SVC stack; we stay in SVC */
	msr	cpsr_c, #(MODE_SVC | NOINT)
	ldr	sp, =__stack_svc_top
	/* clear BSS (the launcher loads .text + .data only) */
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	mov	r2, #0
1:	cmp	r0, r1
	strlo	r2, [r0], #4
	blo	1b
	/* own vector table: VBAR, low vectors (SCTLR.V = 0); the stock VBAR is kept for diagnostics */
	mrc	p15, 0, r0, c12, c0, 0
	ldr	r1, =vbar_stock
	str	r0, [r1]
	ldr	r0, =vectors
	mcr	p15, 0, r0, c12, c0, 0
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #(1 << 13)
	mcr	p15, 0, r0, c1, c0, 0
	isb
	bl	core_start
2:	b	2b

	.section .data.vbar_stock, "aw"
	.balign 4
	.global vbar_stock
vbar_stock:
	.word	0

/* ---- vector table ---- */
	.section .text.vectors, "ax"
	.balign 32
	.global vectors
vectors:
	ldr	pc, =exc_reset
	ldr	pc, =exc_undef
	ldr	pc, =exc_swi
	ldr	pc, =exc_pabort
	ldr	pc, =exc_dabort
	ldr	pc, =exc_reset          /* reserved */
	ldr	pc, =exc_irq
	ldr	pc, =exc_fiq
	.ltorg

exc_irq:
	sub	lr, lr, #4
	push	{r0-r3, r12, lr}
	mrs	r0, spsr
	push	{r0, r1}               /* keep 8-byte stack alignment */
	bl	irq_dispatch
	pop	{r0, r1}
	msr	spsr_cxsf, r0
	ldm	sp!, {r0-r3, r12, pc}^

/* All faults: save registers on the exception stack as struct crash frame and call crash_handler(type, frame). */
.macro FAULT type, adj
	sub	lr, lr, #\adj
	push	{lr}                     /* pc of the faulting instruction (approx. for undef/swi) */
	push	{r0-r12}
	mov	r0, #\type
	mov	r1, sp
	bl	crash_handler            /* does not return */
3:	b	3b
.endm

exc_undef:	FAULT 1, 4
exc_pabort:	FAULT 2, 4
exc_dabort:	FAULT 3, 8
exc_swi:	FAULT 4, 0
exc_fiq:	FAULT 5, 4
exc_reset:	FAULT 7, 0

	.ltorg
