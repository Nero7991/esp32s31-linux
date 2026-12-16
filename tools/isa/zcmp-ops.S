/*
 * Zcmp test functions for s31isatest.c. The Buildroot toolchain's binutils 2.42 does
 * not know Zcmp, so build.sh assembles this file with ESP-IDF's riscv32-esp-elf-as
 * (-march=rv32imac_zicsr_zifencei_zcb_zcmp -mabi=ilp32) and links the object with the
 * musl toolchain.
 *
 * Zcmp 1.0: cm.push stores the listed registers from sp-4 downwards in the order
 * s11 .. s0, ra (so ra lands lowest), then sp -= adj. cm.pop / cm.popret / cm.popretz
 * load them back and add adj to sp; popretz also sets a0 = 0; popret and popretz
 * return through the restored ra.
 */
	.text
	.option norelax

.macro FN name
	.globl \name
	.type \name, @function
	.p2align 2
\name:
.endm

/* Save and restore the caller's ra and s0..s11 with plain instructions. */
.macro SAVE
	addi sp, sp, -64
	sw ra, 60(sp)
	sw s0, 0(sp)
	sw s1, 4(sp)
	sw s2, 8(sp)
	sw s3, 12(sp)
	sw s4, 16(sp)
	sw s5, 20(sp)
	sw s6, 24(sp)
	sw s7, 28(sp)
	sw s8, 32(sp)
	sw s9, 36(sp)
	sw s10, 40(sp)
	sw s11, 44(sp)
.endm
.macro RESTORE
	lw ra, 60(sp)
	lw s0, 0(sp)
	lw s1, 4(sp)
	lw s2, 8(sp)
	lw s3, 12(sp)
	lw s4, 16(sp)
	lw s5, 20(sp)
	lw s6, 24(sp)
	lw s7, 28(sp)
	lw s8, 32(sp)
	lw s9, 36(sp)
	lw s10, 40(sp)
	lw s11, 44(sp)
	addi sp, sp, 64
.endm

/* ra = 0x1110, s0..s11 = 0x5000 + 16*i (1..12): distinct, easy to read in a dump. */
.macro MAGIC
	li ra, 0x1110
	li s0, 0x5010
	li s1, 0x5020
	li s2, 0x5030
	li s3, 0x5040
	li s4, 0x5050
	li s5, 0x5060
	li s6, 0x5070
	li s7, 0x5080
	li s8, 0x5090
	li s9, 0x50a0
	li s10, 0x50b0
	li s11, 0x50c0
.endm
.macro ZERO
	li ra, 0
	li s0, 0
	li s1, 0
	li s2, 0
	li s3, 0
	li s4, 0
	li s5, 0
	li s6, 0
	li s7, 0
	li s8, 0
	li s9, 0
	li s10, 0
	li s11, 0
.endm

/*
 * void name(uint32_t *out)
 *   out[0]      old sp - sp after cm.push
 *   out[1]      old sp - sp after cm.pop (0)
 *   out[2..29]  the 28 words from the new sp upwards, right after cm.push
 *   out[30..41] s0..s11 after cm.pop (listed ones restored, the rest 0)
 *   out[42]     ra after cm.pop
 */
.macro PUSHPOP name, adj, list:vararg
	FN \name
	SAVE
	mv t6, a0
	MAGIC
	mv t5, sp
	cm.push \list, -\adj
	sub t4, t5, sp
	sw t4, 0(t6)
	mv t0, sp
	addi t1, t6, 8
	li t2, 28
1:	lw t3, 0(t0)
	sw t3, 0(t1)
	addi t0, t0, 4
	addi t1, t1, 4
	addi t2, t2, -1
	bnez t2, 1b
	ZERO
	cm.pop \list, \adj
	sub t4, t5, sp
	sw t4, 4(t6)
	sw s0, 120(t6)
	sw s1, 124(t6)
	sw s2, 128(t6)
	sw s3, 132(t6)
	sw s4, 136(t6)
	sw s5, 140(t6)
	sw s6, 144(t6)
	sw s7, 148(t6)
	sw s8, 152(t6)
	sw s9, 156(t6)
	sw s10, 160(t6)
	sw s11, 164(t6)
	sw ra, 168(t6)
	RESTORE
	ret
	.size \name, . - \name
.endm

	PUSHPOP z_pp_all64, 64, {ra, s0-s11}
	PUSHPOP z_pp_all112, 112, {ra, s0-s11}
	PUSHPOP z_pp_s3_64, 64, {ra, s0-s3}
	PUSHPOP z_pp_ra16, 16, {ra}
	PUSHPOP z_pp_s0_32, 32, {ra, s0}

/*
 * uint32_t z_popret(uint32_t x, uint32_t *out): calls an inner function that
 * pushes {ra, s0-s2}, sets s0..s2 to x+1, x+2, x+3, returns x+1 via cm.popret.
 * out[0..2] = s0..s2 after the return (restored: 0x5010, 0x5020, 0x5030),
 * out[3] = 1 when execution came back to the instruction after the call.
 */
	FN z_popret_inner
	cm.push {ra, s0-s2}, -32
	addi s0, a0, 1
	addi s1, a0, 2
	addi s2, a0, 3
	li ra, 0
	mv a0, s0
	cm.popret {ra, s0-s2}, 32
	.size z_popret_inner, . - z_popret_inner

	FN z_popret
	SAVE
	mv t6, a1
	MAGIC
	sw zero, 12(t6)
	call z_popret_inner
	li t0, 1
	sw t0, 12(t6)
	sw s0, 0(t6)
	sw s1, 4(t6)
	sw s2, 8(t6)
	RESTORE
	ret
	.size z_popret, . - z_popret

/*
 * uint32_t z_popretz(uint32_t *out): inner function pushes {ra, s0}, puts 77 in a0
 * and garbage in s0, returns via cm.popretz: a0 must be 0, s0 restored.
 * out[0] = s0 after the return (0x5010).
 */
	FN z_popretz_inner
	cm.push {ra, s0}, -16
	li a0, 77
	li s0, 0x777
	cm.popretz {ra, s0}, 16
	.size z_popretz_inner, . - z_popretz_inner

	FN z_popretz
	SAVE
	mv t6, a0
	MAGIC
	li a0, 99
	call z_popretz_inner
	sw s0, 0(t6)
	RESTORE
	ret
	.size z_popretz, . - z_popretz

/*
 * void z_mv(uint32_t a, uint32_t b, uint32_t *out)
 *   cm.mvsa01 s0, s1   (s0 = a, s1 = b);  cm.mva01s s1, s0  (a0 = b, a1 = a)
 *   cm.mvsa01 s2, s7   (s2 = a, s7 = b);  cm.mva01s s7, s2  (a0 = b, a1 = a)
 *   out[0..3] = s0, s1, a0, a1 after the first pair; out[4..7] the same for the second.
 */
	FN z_mv
	SAVE
	mv t6, a2
	mv t0, a0
	mv t1, a1
	cm.mvsa01 s0, s1
	li a0, 0
	li a1, 0
	cm.mva01s s1, s0
	sw s0, 0(t6)
	sw s1, 4(t6)
	sw a0, 8(t6)
	sw a1, 12(t6)
	mv a0, t0
	mv a1, t1
	cm.mvsa01 s2, s7
	li a0, 0
	li a1, 0
	cm.mva01s s7, s2
	sw s2, 16(t6)
	sw s7, 20(t6)
	sw a0, 24(t6)
	sw a1, 28(t6)
	RESTORE
	ret
	.size z_mv, . - z_mv

	.section .note.GNU-stack,"",@progbits
