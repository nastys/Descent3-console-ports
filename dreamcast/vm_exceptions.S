! Exception entry for virtual_memory.cpp. KallistiOS has a hook for these exceptions, which saves all registers first.
! The processor only remembers 64 pages, so there are thousands of misses per frame. Those for pages in memory are
! dealt with here.

	.text
	.align	12
	.globl	_vm_vectors
_vm_vectors:
! The Flycast emulator only emulates the unit if this text is at 0x8C0110A8, where Windows CE games have it. This file
! is the first to be linked, so that it is.
	.org	_vm_vectors + 0xA8
	.irpc	c, "SH-4 Kernel"
	.ascii	"\c"
	.byte	0
	.endr
	.org	_vm_vectors + 0x100
! 0x100: general exceptions
	nop
	mov.l	1f, r0
	jmp	@r0
	mov	#1, r4
	.align	2
1:	.long	_irq_save_regs
	.org	_vm_vectors + 0x400

! 0x400: no translation for an address. The registers are those of the other bank, but interrupt handlers use them
! as well, so save them. No stack is in virtual memory.
	mov.l	r0, @-r15
	mov.l	r1, @-r15
	mov.l	r2, @-r15
	mov.l	r3, @-r15
	mov	#-1, r0
	shll16	r0
	shll8	r0		! 0xff000000, the registers of the unit
	mov.l	@(12, r0), r1	! TEA, the address
	mov.l	base, r2
	sub	r2, r1
	mov.l	size, r2
	cmp/hs	r2, r1
	bt	slow
	mov.l	table, r3
	shlr8	r1
	shlr2	r1		! page number * 4, and 2 bits more
	mov	#-4, r2
	and	r2, r1
	add	r1, r3
	mov.l	base, r2
	shll8	r1
	shll2	r1
	add	r1, r2
	mov.l	r2, @r0		! PTEH, the start of the page. It has bits 10 and 11 as well now, and vm_forget() would not find it.
	mov.l	@r3, r1
	mov.l	@(0x24, r0), r2	! EXPEVT: 0x40 for reads and 0x60 for writes
	tst	r1, r1
	bt	slow
	add	#-0x60, r2
	tst	r2, r2
	bf	1f
	mov	#4, r2		! dirty
	or	r2, r1
1:	mov.l	used, r2
	or	r2, r1
	mov.l	r1, @r3
	shll2	r1		! the highest two bits are ours
	shlr2	r1
	mov.l	r1, @(4, r0)	! PTEL
	ldtlb
	nop
	mov.l	@r15+, r3
	mov.l	@r15+, r2
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	rte
	nop
slow:
	mov.l	@r15+, r3
	mov.l	@r15+, r2
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	mov.l	1f, r0
	jmp	@r0
	mov	#2, r4
	.align	2
1:	.long	_irq_save_regs
base:	.long	VM_BASE
size:	.long	VM_SIZE
used:	.long	0x80000000
table:	.long	_vm_table
	.org	_vm_vectors + 0x600

! 0x600: interrupts
	nop
	mov.l	1f, r0
	jmp	@r0
	mov	#3, r4
	.align	2
1:	.long	_irq_save_regs

! void vm_set_vectors(void)
	.align	2
	.globl	_vm_set_vectors
_vm_set_vectors:
	mov.l	1f, r0
	ldc	r0, vbr
	rts
	nop
	.align	2
1:	.long	_vm_vectors

! void vm_forget(uint32_t address): removes the translation of a page. Must run uncached.
	.align	5
	.globl	_vm_forget
_vm_forget:
	mova	2f, r0
	mov.l	1f, r1
	or	r1, r0
	mov.l	3f, r1
	jmp	@r0
	nop
	.align	2
1:	.long	0x20000000
3:	.long	0xf6000080	! address array of the UTLB, finding the entry by its contents
	.align	2
2:	mov.l	r4, @r1
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	rts
	nop
