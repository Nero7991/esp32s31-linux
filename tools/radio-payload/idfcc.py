#!/usr/bin/env python3
"""Compile one ESP-IDF source with the include paths and defines an existing ESP-IDF
build used for it (compile_commands.json), but with our own machine flags.
usage: idfcc.py <compile_commands.json> <source or 'like:<source>'> <out.o> [extra gcc args]"""
import json, shlex, subprocess, sys
cc_json, src, out = sys.argv[1:4]
extra = sys.argv[4:]
like = src
real = None
if src.startswith("like:"):
    like, real = src[5:].split("=", 1)
cmd = None
for e in json.load(open(cc_json)):
    if e["file"].endswith(like):
        cmd = shlex.split(e["command"]); break
if cmd is None:
    sys.exit("not in compile_commands: " + like)
keep = [cmd[0]]
skip = False
for a in cmd[1:]:
    if skip: skip = False; continue
    if a in ("-o", "-c"): skip = (a == "-o"); continue
    if a.startswith("@") or a.startswith("-W") or a.startswith("-g") or a.startswith("-fdiagnostics"):
        continue
    if a.endswith(like): continue
    keep.append(a)
keep += ["-mabi=ilp32f", "-march=rv32imafc_zicsr_zifencei", "-specs=picolibc.specs",
         "-D__STDC_WANT_LIB_EXT1__=0", "-Os", "-fno-jump-tables"]
if not any(a.startswith("-W") for a in extra):
    keep.append("-w")
keep += extra
keep += ["-c", real or e["file"], "-o", out]
r = subprocess.run(keep)
sys.exit(r.returncode)
