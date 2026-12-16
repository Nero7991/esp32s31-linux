#!/usr/bin/env bash
# Build the radio payload object that is linked into the kernel.
#
# Wi-Fi (stage 2 on) and the Bluetooth controller (stage 6a). Inputs:
#   - Espressif's binary libraries for esp32s31 (Apache-2.0, not committed
#     here): libcore, libnet80211, libpp, libmesh, libespnow, libphy, libcoexist,
#     and for Bluetooth libble_app, libbtdm_common, libbtbb;
#   - a few ESP-IDF sources compiled unmodified from the ESP-IDF checkout
#     (idf-sources.txt for Wi-Fi, supp-sources.txt for the WPA2-PSK supplicant,
#     bt-sources.txt for Bluetooth);
#   - our glue (glue/*.c, glue/bt/*.c): OS adapters, stubs, entry points.
# They are linked into one relocatable object with unused sections discarded.
# Every symbol that is still undefined must be one of:
#   - a kernel import listed in imports.txt (s31k_*, implemented by the driver),
#   - a mask ROM or peripheral address from ESP-IDF's linker scripts, which
#     becomes an absolute symbol,
#   - a compiler support function, taken from the toolchain's libgcc/libm.
# Anything else fails the build. Only the names in exports.txt stay global,
# and the ELF header is rewritten so the single-float (ILP32F) object links
# into our soft-float (ILP32) kernel.
#
# The output must never be committed: it contains Espressif's binary code.
#
# Usage: build.sh [output.o]
# Environment:
#   CROSS         binutils prefix (default: Buildroot host toolchain)
#   LIBS          directory with wifi/ phy/ coex/ bt/ library trees, clones of
#                 esp32-wifi-lib, esp-phy-lib, esp-coex-lib and esp32s31-bt-lib
#                 (default: the submodules of the ESP-IDF tree, which is where
#                 prepare-idf.sh checks their commits)
#   IDF_PATH_S31  ESP-IDF tree with esp32s31 support (default: ~/esp/s31-master)
#   IDF_BUILD     build directory of an ESP-IDF esp32s31 Wi-Fi app, for
#                 compile_commands.json and sdkconfig.h
#                 (default: src/idf-apps/radio-ref/build, from tools/idf-radio-ref)
#   IDF_BUILD_BT  build directory of an ESP-IDF esp32s31 controller-only
#                 Bluetooth app, for the Bluetooth sources
#                 (default: src/idf-apps/bt-hci-ref/build, from tools/idf-bt-hci-ref)
#   CAL_INJECT    a file of 1904 bytes: PHY calibration data that every PHY
#                 start uses in place of a calibration (experiment for
#                 docs/debugging/2026-12-14_wifi-upload-varies-at-full-tx-power.md;
#                 the data belongs to one board, never for an image that is kept)
#   BT=0          leave Bluetooth out (the stage 2 to 4 payload)
#   BT_LP_DEBUG=1 add glue/bt/debug/s31_bt_lp_debug.c: measurements around the
#                 Bluetooth controller's wake from sleep and a probe of the
#                 low-power timer ("bt lp 2" in /proc/s31radio). Not for an
#                 image that is kept.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CROSS="${CROSS:-$ROOT/src/buildroot/output/host/bin/riscv64-esp-linux-musl-}"
IDF="${IDF_PATH_S31:-$HOME/esp/s31-master}"
if [ -n "${LIBS:-}" ]; then
	LIB_WIFI="$LIBS/wifi/esp32s31" LIB_PHY="$LIBS/phy/esp32s31" LIB_COEX="$LIBS/coex/esp32s31" LIB_BT="$LIBS/bt"
else
	LIB_WIFI="$IDF/components/esp_wifi/lib/esp32s31"
	LIB_PHY="$IDF/components/esp_phy/lib/esp32s31"
	LIB_COEX="$IDF/components/esp_coex/lib/esp32s31"
	LIB_BT="$IDF/components/bt/controller/lib_esp32s31/esp32s31-bt-lib"
fi
IDF_BUILD="${IDF_BUILD:-$ROOT/src/idf-apps/radio-ref/build}"
CCJ="$IDF_BUILD/compile_commands.json"
IDF_BUILD_BT="${IDF_BUILD_BT:-$ROOT/src/idf-apps/bt-hci-ref/build}"
CCJ_BT="$IDF_BUILD_BT/compile_commands.json"
BT="${BT:-1}"
OUT="${1:-$ROOT/src/radio-payload/esp32s31-radio-payload.o}"
WORK="$(dirname "$OUT")/work"

ARCHIVES=(
	"$LIB_WIFI/libcore.a"
	"$LIB_WIFI/libnet80211.a"
	"$LIB_WIFI/libpp.a"
	"$LIB_WIFI/libmesh.a"
	"$LIB_WIFI/libespnow.a"
	"$LIB_PHY/libphy.a"
	"$LIB_COEX/libcoexist.a"
)
if [ "$BT" = 1 ]; then
	ARCHIVES+=(
		"$LIB_BT/libble_app.a"
		"$LIB_BT/libbtdm_common.a"
		"$LIB_PHY/libbtbb.a"
	)
	[ -e "$CCJ_BT" ] || { echo "missing: $CCJ_BT" >&2; exit 1; }
fi
for f in "${ARCHIVES[@]}" "$CCJ" "$IDF/components/esp_rom/esp32s31/ld/esp32s31.rom.phy.ld"; do
	[ -e "$f" ] || { echo "missing: $f" >&2; exit 1; }
done
rm -rf "$WORK"
mkdir -p "$WORK/obj"

# 1. Compile the ESP-IDF sources and the glue (ESP-IDF's riscv32-esp-elf-gcc,
#    found through compile_commands.json).
objs=()
while read -r src; do
	case "$src" in ''|'#'*) continue ;; esac
	# shellcheck disable=SC2086
	set -- $src
	o="$WORK/obj/$(basename "$1" .c).o"
	src1="$1"; shift
	# CAL_INJECT: phy_init.c calls the glue's wrapper instead of the library.
	if [ -n "${CAL_INJECT:-}" ] && [ "$(basename "$src1")" = phy_init.c ]; then
		set -- "$@" -Dregister_chipv7_phy=s31_register_chipv7_phy
	fi
	python3 "$HERE/idfcc.py" "$CCJ" "$src1" "$o" "$@"
	objs+=("$o")
done < "$HERE/idf-sources.txt"
# The supplicant subset (stage 5), every file with the include paths of the
# reference build's wpa.c. -U removes what ESP-IDF's CMakeLists.txt defines for
# the features left out; glue/supp-config/sdkconfig.h does the same for the
# sdkconfig options. DEBUG_PRINT must stay undefined: the supplicant's debug
# output includes key dumps.
SUPP_FLAGS=(-iquote "$HERE/glue/supp-config"
	-UCONFIG_CRYPTO_MBEDTLS -DCONFIG_CRYPTO_INTERNAL -UCONFIG_FAST_PSK
	-UCONFIG_WPA3_SAE -UCONFIG_SAE -UCONFIG_SAE_H2E -UCONFIG_SAE_PK
	-UCONFIG_OWE_STA -UCONFIG_OWE_SOFTAP -UCONFIG_WPA3_COMPAT -UCONFIG_GMAC
	-UCONFIG_WPS -UCONFIG_ECC -UUSE_WPA2_TASK
	-UEAP_PEER_METHOD -UEAP_GTC -UEAP_MSCHAPv2 -UEAP_PEAP -UEAP_TLS -UEAP_TTLS
	-UDEBUG_PRINT)
SUPP_LIKE="wpa_supplicant/src/rsn_supp/wpa.c"
while read -r src; do
	case "$src" in ''|'#'*) continue ;; esac
	# shellcheck disable=SC2086
	set -- $src
	o="$WORK/obj/wpa_$(basename "$1" .c).o"
	src1="$1"; shift
	python3 "$HERE/idfcc.py" "$CCJ" "like:$SUPP_LIKE=$IDF/components/wpa_supplicant/$src1" "$o" \
		"${SUPP_FLAGS[@]}" "$@"
	objs+=("$o")
done < "$HERE/supp-sources.txt"
# Glue that needs the supplicant's private headers and configuration.
for src in "$HERE"/glue/supp/*.c; do
	o="$WORK/obj/$(basename "$src" .c).o"
	python3 "$HERE/idfcc.py" "$CCJ" "like:$SUPP_LIKE=$src" "$o" "${SUPP_FLAGS[@]}" \
		-I"$HERE/glue" -Wall -Wno-unused-parameter -Wno-builtin-declaration-mismatch
	objs+=("$o")
done
GLUE_FLAGS=()
if [ -n "${CAL_INJECT:-}" ]; then
	[ "$(stat -c %s "$CAL_INJECT")" = 1904 ] || { echo "CAL_INJECT: not 1904 bytes" >&2; exit 1; }
	{ echo "static const uint8_t s31_cal_inject[1904] = {"; od -An -v -tx1 "$CAL_INJECT" |
		sed 's/ \([0-9a-f][0-9a-f]\)/0x\1,/g'; echo "};"; } > "$WORK/s31_cal_inject.h"
	GLUE_FLAGS=(-DS31_CAL_INJECT -I"$WORK")
fi
for src in "$HERE"/glue/*.c; do
	o="$WORK/obj/$(basename "$src" .c).o"
	python3 "$HERE/idfcc.py" "$CCJ" "like:esp_wifi/src/wifi_init.c=$src" "$o" \
		-I"$HERE/glue" -Wall -Wno-unused-parameter -Wno-builtin-declaration-mismatch "${GLUE_FLAGS[@]}"
	objs+=("$o")
done
if [ "$BT" = 1 ]; then
	while read -r src; do
		case "$src" in ''|'#'*) continue ;; esac
		# shellcheck disable=SC2086
		set -- $src
		o="$WORK/obj/bt_$(basename "$1" .c).o"
		src1="$1"; shift
		# The debug glue wraps the library's critical section calls.
		if [ "${BT_LP_DEBUG:-0}" = 1 ] && [ "$(basename "$src1")" = btdm_osal_freertos.c ]; then
			set -- "$@" -Dwr_btdm_osal_hw_enter_critical=s31b_idf_hw_enter_critical \
				-Dwr_btdm_osal_hw_exit_critical=s31b_idf_hw_exit_critical
		fi
		python3 "$HERE/idfcc.py" "$CCJ_BT" "$src1" "$o" "$@"
		objs+=("$o")
	done < "$HERE/bt-sources.txt"
	btglue=("$HERE"/glue/bt/*.c)
	[ "${BT_LP_DEBUG:-0}" = 1 ] && btglue+=("$HERE"/glue/bt/debug/*.c)
	for src in "${btglue[@]}"; do
		o="$WORK/obj/$(basename "$src" .c).o"
		python3 "$HERE/idfcc.py" "$CCJ_BT" "like:bt/controller/esp32s31/bt.c=$src" "$o" \
			-I"$HERE/glue" -I"$HERE/glue/bt" -Wall -Wno-unused-parameter -Wno-builtin-declaration-mismatch
		objs+=("$o")
	done
fi
IDF_CC="$(python3 - "$CCJ" <<'PY'
import json, shlex, sys
print(shlex.split(json.load(open(sys.argv[1]))[0]["command"])[0])
PY
)"
MFLAGS=(-mabi=ilp32f -march=rv32imafc_zicsr_zifencei)
LIBGCC="$("$IDF_CC" "${MFLAGS[@]}" -print-libgcc-file-name)"
LIBM="$("$IDF_CC" "${MFLAGS[@]}" -print-file-name=libm.a)"

# 2. Absolute addresses ESP-IDF's linker scripts define: mask ROM entry points
#    and data, and the peripheral register blocks.
python3 - "$WORK/abs-all.txt" "$IDF"/components/esp_rom/esp32s31/ld/esp32s31.rom*.ld \
	"$IDF"/components/soc/esp32s31/ld/esp32s31.peripherals.ld <<'PY'
import re, sys
out, files = sys.argv[1], sys.argv[2:]
pat = re.compile(r'^\s*(?:PROVIDE\s*\(\s*)?([A-Za-z_]\w*)\s*=\s*(0x[0-9a-fA-F]+|[A-Za-z_]\w*)\s*\)?\s*;')
val = {}
for f in files:
    for line in open(f):
        m = pat.match(line)
        if m:
            val.setdefault(m.group(1), m.group(2))
def resolve(n, depth=0):
    v = val.get(n)
    if v is None or depth > 8:
        return None
    return v if v.startswith("0x") else resolve(v, depth + 1)
with open(out, "w") as o:
    for n in sorted(val):
        a = resolve(n)
        if a:
            o.write("%s %s\n" % (n, a))
PY

roots=()
while read -r sym; do
	case "$sym" in s31r_payload_*|'') continue ;; esac
	[ "$BT" = 1 ] || case "$sym" in s31b_*) continue ;; esac
	roots+=(-u "$sym")
done < "$HERE/exports.txt"

# 3. Link, then resolve what is left. Repeated because the compiler support
#    functions pulled in by one pass can need ROM symbols of their own.
: > "$WORK/abs-used.txt"
: > "$WORK/abssyms.S"
"${CROSS}gcc" -march=rv32imafc -mabi=ilp32f -c "$WORK/abssyms.S" -o "$WORK/abssyms.o"
for pass in 1 2 3 4; do
	"${CROSS}ld" -m elf32lriscv -r -d --gc-sections "${roots[@]}" \
		"${objs[@]}" "$WORK/abssyms.o" \
		--start-group "${ARCHIVES[@]}" --end-group \
		$( [ "$pass" -gt 1 ] && echo "$LIBGCC $LIBM" ) \
		-T "$HERE/sections.lds" -o "$WORK/linked.o"
	# Undefined symbols that a relocation really refers to (ld -r keeps the
	# ones that were only used by discarded sections in the symbol table).
	"${CROSS}objcopy" --strip-unneeded "$WORK/linked.o" "$WORK/needed.o"
	"${CROSS}nm" -u "$WORK/needed.o" | awk '{print $2}' | sort -u > "$WORK/undefined.txt"
	more=0
	: > "$WORK/unresolved.txt"
	while read -r sym; do
		grep -qx "$sym" "$HERE/imports.txt" && continue
		addr="$(awk -v s="$sym" '$1 == s {print $2}' "$WORK/abs-all.txt")"
		if [ -n "$addr" ]; then
			echo "$sym $addr" >> "$WORK/abs-used.txt"
			printf '\t.globl %s\n\t.set %s, %s\n' "$sym" "$sym" "$addr" >> "$WORK/abssyms.S"
			more=1
		else
			echo "$sym" >> "$WORK/unresolved.txt"
		fi
	done < "$WORK/undefined.txt"
	"${CROSS}gcc" -march=rv32imafc -mabi=ilp32f -c "$WORK/abssyms.S" -o "$WORK/abssyms.o"
	if [ "$more" = 0 ] && [ "$pass" -gt 1 ]; then
		break
	fi
done
if [ -s "$WORK/unresolved.txt" ]; then
	echo "unresolved symbols:" >&2
	cat "$WORK/unresolved.txt" >&2
	exit 1
fi

# 4. Nothing may be left outside the five sections the kernel link expects.
bad="$("${CROSS}readelf" -SW "$WORK/linked.o" |
	awk '$2 ~ /^\./ || $3 ~ /^\./ {n = ($2 ~ /^\./) ? $2 : $3; print n}' |
	grep -v -E '^\.(text|s31iram|rodata|data|bss|rela\.(text|s31iram|rodata|data)|symtab|strtab|shstrtab|riscv\.attributes)$' || true)"
if [ -n "$bad" ]; then
	echo "unexpected sections in the payload:" >&2
	echo "$bad" >&2
	exit 1
fi

#    The library functions that must be in .s31iram are there.
if [ "$BT" = 1 ]; then
	while read -r sym; do
		case "$sym" in ''|'#'*) continue ;; esac
		"${CROSS}objdump" -t "$WORK/linked.o" |
			awk -v s="$sym" '$NF == s && $(NF - 2) == ".s31iram" {found = 1} END {exit !found}' ||
			{ echo "$sym is not in .s31iram (sections.lds, iram-symbols.txt)" >&2; exit 1; }
	done < "$HERE/iram-symbols.txt"
fi

# 5. Keep only the entry points global, and drop the undefined symbols that
#    no relocation uses any more (objcopy refuses to strip one that is used).
"${CROSS}nm" -u "$WORK/linked.o" | awk '{print $2}' | sort -u |
	grep -v -x -F -f "$HERE/imports.txt" > "$WORK/unused-undefined.txt" || true
"${CROSS}objcopy" --keep-global-symbols="$HERE/exports.txt" \
	--strip-symbols="$WORK/unused-undefined.txt" \
	--remove-section=.riscv.attributes \
	"$WORK/linked.o" "$WORK/payload.o"
left="$("${CROSS}nm" -u "$WORK/payload.o" | awk '{print $2}' | grep -v -x -F -f "$HERE/imports.txt" || true)"
if [ -n "$left" ]; then
	echo "undefined symbols that are not kernel imports:" >&2
	echo "$left" >&2
	exit 1
fi

# 6. ELF e_flags: drop the float ABI bits (0x6), keep RVC (0x1). The kernel is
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
echo "absolute (ROM and peripheral) symbols used: $(sort -u "$WORK/abs-used.txt" | wc -l)"
echo "kernel imports:"
"${CROSS}nm" -u "$OUT" | awk '{print $2}' | tr '\n' ' '
echo
echo "global definitions:"
"${CROSS}nm" -g --defined-only "$OUT"
