/*
 * One function per instruction of Zba, Zbb, Zbs and Zcb, for s31isatest.c.
 * Assembled with -march=rv32imac_zicsr_zifencei_zba_zbb_zbs_zcb (the Buildroot
 * toolchain's binutils 2.42 knows these; Zcmp is in zcmp-ops.S).
 *
 * BIN  name, insn   uint32_t name(uint32_t a, uint32_t b)   insn a0, a0, a1
 * UN   name, insn   uint32_t name(uint32_t a)               insn a0, a0
 * IMM  name, insn, k                                        insn a0, a0, k
 * The c.* forms take registers x8..x15 (a0..a5, s0, s1) and must assemble to 2 bytes;
 * build.sh checks that in the disassembly.
 */
	.text
	.option norelax

.macro FN name
	.globl \name
	.type \name, @function
	.p2align 2
\name:
.endm

.macro BIN name, insn
	FN \name
	\insn a0, a0, a1
	ret
	.size \name, . - \name
.endm

.macro UN name, insn
	FN \name
	\insn a0, a0
	ret
	.size \name, . - \name
.endm

.macro IMM name, insn, k
	FN \name
	\insn a0, a0, \k
	ret
	.size \name, . - \name
.endm

/* The 32-bit forms: no automatic compression (sext.b a0, a0 would become c.sext.b). */
	.option push
	.option norvc

/* Zba */
	BIN t_sh1add, sh1add
	BIN t_sh2add, sh2add
	BIN t_sh3add, sh3add

/* Zbb */
	BIN t_andn, andn
	BIN t_orn, orn
	BIN t_xnor, xnor
	BIN t_min, min
	BIN t_minu, minu
	BIN t_max, max
	BIN t_maxu, maxu
	BIN t_rol, rol
	BIN t_ror, ror
	UN t_clz, clz
	UN t_ctz, ctz
	UN t_cpop, cpop
	UN t_sext_b, sext.b
	UN t_sext_h, sext.h
	UN t_zext_h, zext.h
	UN t_orc_b, orc.b
	UN t_rev8, rev8
	IMM t_rori_1, rori, 1
	IMM t_rori_13, rori, 13
	IMM t_rori_31, rori, 31

/* Zbs */
	BIN t_bclr, bclr
	BIN t_bset, bset
	BIN t_binv, binv
	BIN t_bext, bext
	IMM t_bclri_0, bclri, 0
	IMM t_bclri_31, bclri, 31
	IMM t_bseti_5, bseti, 5
	IMM t_bseti_31, bseti, 31
	IMM t_binvi_17, binvi, 17
	IMM t_bexti_0, bexti, 0
	IMM t_bexti_31, bexti, 31

	.option pop

/* Zcb: loads take a pointer in a0, stores a pointer in a0 and the value in a1. */
.macro CLD name, insn, off
	FN \name
	\insn a0, \off(a0)
	ret
	.size \name, . - \name
.endm
.macro CST name, insn, off
	FN \name
	\insn a1, \off(a0)
	ret
	.size \name, . - \name
.endm
.macro CUN name, insn
	FN \name
	\insn a0
	ret
	.size \name, . - \name
.endm
	CLD t_c_lbu_0, c.lbu, 0
	CLD t_c_lbu_1, c.lbu, 1
	CLD t_c_lbu_2, c.lbu, 2
	CLD t_c_lbu_3, c.lbu, 3
	CLD t_c_lhu_0, c.lhu, 0
	CLD t_c_lhu_2, c.lhu, 2
	CLD t_c_lh_0, c.lh, 0
	CLD t_c_lh_2, c.lh, 2
	CST t_c_sb_0, c.sb, 0
	CST t_c_sb_1, c.sb, 1
	CST t_c_sb_2, c.sb, 2
	CST t_c_sb_3, c.sb, 3
	CST t_c_sh_0, c.sh, 0
	CST t_c_sh_2, c.sh, 2
	CUN t_c_zext_b, c.zext.b
	CUN t_c_sext_b, c.sext.b
	CUN t_c_zext_h, c.zext.h
	CUN t_c_sext_h, c.sext.h
	CUN t_c_not, c.not

	FN t_c_mul
	c.mul a0, a1
	ret
	.size t_c_mul, . - t_c_mul

	.section .note.GNU-stack,"",@progbits
