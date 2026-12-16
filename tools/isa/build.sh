#!/usr/bin/env bash
# Build s31isatest (static) and check its disassembly: every instruction under test
# is present, the c.* forms are 2 bytes, and the reference code (s31isatest.c) uses
# none of the new instructions.
#
#   tools/isa/build.sh <output file>
#
# Environment: BR_OUT (default out-radio-32m-pinned) for the Buildroot toolchain,
# IDF_AS for an assembler that knows Zcmp (default: ESP-IDF's riscv32-esp-elf-as
# under ~/.espressif; binutils 2.42 of the Buildroot toolchain does not).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUTFILE="${1:?usage: build.sh <output file>}"
BIN="$ROOT/src/${BR_OUT:-out-radio-32m-pinned}/host/bin"
CC="$BIN/riscv64-esp-linux-musl-gcc"
OBJDUMP="$BIN/riscv64-esp-linux-musl-objdump"
IDF_AS="${IDF_AS:-$(ls -d "$HOME"/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-as 2>/dev/null | sort -V | tail -1)}"
[ -x "$IDF_AS" ] || { echo "no Zcmp-capable assembler; set IDF_AS" >&2; exit 1; }
IDF_OBJDUMP="${IDF_AS%-as}-objdump"
BASE=rv32imac_zicsr_zifencei
EXT=${BASE}_zba_zbb_zbs_zcb
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT
S="$ROOT/tools/isa"

"$CC" -march=$BASE -mabi=ilp32 -O2 -Wall -Werror -c -o "$W/main.o" "$S/s31isatest.c"
"$CC" -march=$EXT -mabi=ilp32 -O2 -Wall -Werror -c -o "$W/cgen.o" "$S/isa-cgen.c"
"$CC" -march=$EXT -mabi=ilp32 -c -o "$W/ops.o" "$S/isa-ops.S"
# -mno-arch-attr: the musl linker (binutils 2.42) would not accept zcmp in the
# object's architecture attribute.
"$IDF_AS" -march=${BASE}_zcb_zcmp -mabi=ilp32 -mno-arch-attr -o "$W/zcmp.o" "$S/zcmp-ops.S"
"$CC" -static -o "$OUTFILE" "$W/main.o" "$W/cgen.o" "$W/ops.o" "$W/zcmp.o" -lpthread

fail=0
# The reference must be plain RV32IMAC.
if "$OBJDUMP" -d "$W/main.o" | grep -E '\s(sh[123]add|andn|orn|xnor|clz|ctz|cpop|minu?|maxu?|rol|rori?|sext\.[bh]|zext\.h|orc\.b|rev8|b(clr|set|inv|ext)i?|c\.(lbu|lhu|lh|sb|sh|zext|sext|not|mul))\s'; then
	echo "the reference code uses an instruction under test" >&2; fail=1
fi
# Every instruction under test, with its size (c.* must be 2 bytes, the rest 4).
dis="$("$IDF_OBJDUMP" -d -M no-aliases "$W/ops.o" "$W/zcmp.o" "$W/cgen.o")"
for i in sh1add sh2add sh3add andn orn xnor min minu max maxu rol ror clz ctz cpop \
	sext.b sext.h zext.h orc.b rev8 rori bclr bset binv bext bclri bseti binvi bexti \
	c.lbu c.lhu c.lh c.sb c.sh c.zext.b c.sext.b c.zext.h c.sext.h c.not c.mul \
	cm.push cm.pop cm.popret cm.popretz cm.mvsa01 cm.mva01s; do
	line="$(printf '%s\n' "$dis" | grep -P "^\s*[0-9a-f]+:\s+[0-9a-f]+\s+\Q$i\E\s" | head -1)" || true
	[ -n "$line" ] || { echo "missing: $i" >&2; fail=1; continue; }
	enc="$(printf '%s\n' "$line" | awk '{print $2}')"
	case "$i" in c.*|cm.*) want=4 ;; *) want=8 ;; esac
	[ "${#enc}" = "$want" ] || { echo "$i: encoding $enc has the wrong size" >&2; fail=1; }
done
# The compiler used the extensions in isa-cgen.c.
cg="$("$OBJDUMP" -d "$W/cgen.o")"
for i in cpop clz ctz rev8 rol min maxu andn bset sh2add sh3add zext.h sext.b; do
	printf '%s\n' "$cg" | grep -qP "\s\Q$i\E\s" || { echo "isa-cgen.c: GCC did not emit $i" >&2; fail=1; }
done
[ "$fail" = 0 ] || exit 1
echo "built $OUTFILE"
