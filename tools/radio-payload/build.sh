#!/usr/bin/env bash
# Build the radio payload object that is linked into the kernel.
#
# Stage 1a: the PHY library only. Takes Espressif's libphy.a for esp32s31 (binary,
# Apache-2.0, not committed here), resolves its mask ROM references to absolute
# symbols taken from ESP-IDF's ROM linker scripts, renames its three non-ROM
# imports to kernel-side glue names, makes every other symbol local, and rewrites
# the ELF header so the single-float (ILP32F) object links into our soft-float
# (ILP32) kernel.
#
# The output must never be committed: it contains Espressif's binary code.
#
# Usage: build.sh [output.o]
# Environment:
#   CROSS     toolchain prefix (default: Buildroot host toolchain)
#   PHY_LIB   path to libphy.a (default: src/ref/libs/phy/esp32s31/libphy.a)
#   ROM_LD    directory with esp32s31.rom*.ld (default: ESP-IDF checkout below)
#   IDF_PATH_S31  ESP-IDF tree with esp32s31 support (default: ~/esp/s31-master)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CROSS="${CROSS:-$ROOT/src/buildroot/output/host/bin/riscv64-esp-linux-musl-}"
PHY_LIB="${PHY_LIB:-$ROOT/src/ref/libs/phy/esp32s31/libphy.a}"
IDF="${IDF_PATH_S31:-$HOME/esp/s31-master}"
ROM_LD="${ROM_LD:-$IDF/components/esp_rom/esp32s31/ld}"
OUT="${1:-$ROOT/src/radio-payload/esp32s31-radio-payload.o}"
WORK="$(dirname "$OUT")/work"

for f in "$PHY_LIB" "$ROM_LD/esp32s31.rom.phy.ld"; do
	[ -e "$f" ] || { echo "missing: $f" >&2; exit 1; }
done
rm -rf "$WORK"
mkdir -p "$WORK"

# 1. One relocatable object from the whole archive, sections coalesced.
"${CROSS}ld" -m elf32lriscv -r -d --whole-archive "$PHY_LIB" --no-whole-archive \
	-T "$HERE/sections.lds" -o "$WORK/libs.o"

# 2. ROM symbol table: every "name = 0x...;" in the ROM linker scripts.
cat "$ROM_LD"/esp32s31.rom*.ld |
	sed -n -E 's/^[[:space:]]*(PROVIDE[[:space:]]*\([[:space:]]*)?([A-Za-z_][A-Za-z0-9_]*)[[:space:]]*=[[:space:]]*(0x[0-9a-fA-F]+)[[:space:]]*\)?[[:space:]]*;.*/\2 \3/p' |
	sort -u -k1,1 > "$WORK/rom-all.txt"

# 3. Resolve undefined symbols: kernel glue import, or ROM address, or fail.
"${CROSS}nm" -u "$WORK/libs.o" | awk '{print $2}' | sort -u > "$WORK/undefined.txt"
: > "$WORK/romsyms.S"
: > "$WORK/rom-used.txt"
: > "$WORK/redefine.txt"
fail=0
while read -r sym; do
	glue="$(awk -v s="$sym" '$1 == s {print $2}' "$HERE/imports.txt")"
	if [ -n "$glue" ]; then
		echo "$sym $glue" >> "$WORK/redefine.txt"
		continue
	fi
	addr="$(awk -v s="$sym" '$1 == s {print $2}' "$WORK/rom-all.txt")"
	if [ -z "$addr" ]; then
		echo "unresolved symbol: $sym" >&2
		fail=1
		continue
	fi
	echo "$sym $addr" >> "$WORK/rom-used.txt"
	printf '\t.globl %s\n\t.set %s, %s\n' "$sym" "$sym" "$addr" >> "$WORK/romsyms.S"
done < "$WORK/undefined.txt"
[ "$fail" = 0 ] || exit 1

"${CROSS}gcc" -march=rv32imafc -mabi=ilp32f -c "$WORK/romsyms.S" -o "$WORK/romsyms.o"
"${CROSS}ld" -m elf32lriscv -r "$WORK/libs.o" "$WORK/romsyms.o" \
	-T "$HERE/sections.lds" -o "$WORK/linked.o"

# 4. Rename imports to the kernel glue, keep only the entry points global.
"${CROSS}objcopy" --redefine-syms="$WORK/redefine.txt" \
	--keep-global-symbols="$HERE/exports.txt" \
	--remove-section=.riscv.attributes \
	"$WORK/linked.o" "$WORK/payload.o"

# 5. ELF e_flags: drop the float ABI bits (0x6), keep RVC (0x1). The kernel is
#    ILP32 soft-float and GNU ld refuses to mix the two. None of the functions
#    crossing the boundary pass floating-point arguments.
python3 - "$WORK/payload.o" <<'PY'
import struct, sys
p = sys.argv[1]
b = bytearray(open(p, "rb").read())
assert b[:4] == b"\x7fELF" and b[4] == 1 and b[5] == 1, "not ELF32 little-endian"
(flags,) = struct.unpack_from("<I", b, 0x24)
struct.pack_into("<I", b, 0x24, flags & ~0x6)
print("e_flags 0x%x -> 0x%x" % (flags, flags & ~0x6))

# Linker relaxation off for the payload: turn every R_RISCV_RELAX (51) into
# R_RISCV_NONE. The kernel's final link otherwise relaxes blob code against
# the kernel's gp and the absolute ROM symbols, and binutils 2.42 dies on it
# (assertion in elfnn-riscv.c, then a segfault).
shoff, = struct.unpack_from("<I", b, 0x20)
shentsize, shnum = struct.unpack_from("<HH", b, 0x2e)
n = 0
for i in range(shnum):
    sh = shoff + i * shentsize
    sh_type, = struct.unpack_from("<I", b, sh + 4)
    off, size = struct.unpack_from("<II", b, sh + 16)
    if sh_type != 4:  # SHT_RELA
        continue
    for r in range(off, off + size, 12):
        info, = struct.unpack_from("<I", b, r + 4)
        if info & 0xff == 51:
            struct.pack_into("<II", b, r + 4, 0, 0)
            n += 1
print("R_RISCV_RELAX relocations neutralised: %d" % n)
open(p, "wb").write(b)
PY

cp "$WORK/payload.o" "$OUT"
echo "payload: $OUT"
"${CROSS}size" "$OUT"
echo "ROM symbols used: $(wc -l < "$WORK/rom-used.txt")"
echo "undefined after link (must be the glue names only):"
"${CROSS}nm" -u "$OUT"
echo "global definitions:"
"${CROSS}nm" -g --defined-only "$OUT"
