#!/usr/bin/env python3
"""stackdepth.py <disasm of firmware> <disasm of ROM> <entry function> [...]
Worst-case stack along direct calls (jal, and lui+jalr to a constant), frame size from
the first 'addi sp,sp,-N' (and 'c.addi16sp'). Indirect calls through registers are not
followed. Disassemblies from objdump -d of fw_dynamic.elf and of the ROM ELF
(~/.espressif/tools/esp-rom-elfs/*/esp32s31_rev0_rom.elf). Record:
docs/perf/2026-12-16_sram-for-radio-heap.md."""
import re, sys
def load(path):
    funcs, order = {}, []
    cur = None
    for line in open(path):
        m = re.match(r'^([0-9a-f]+) <([^>]+)>:', line)
        if m:
            cur = m.group(2); funcs[cur] = {"addr": int(m.group(1), 16), "ins": []}; order.append(cur); continue
        m = re.match(r'^\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)$', line)
        if m and cur:
            funcs[cur]["ins"].append((int(m.group(1), 16), m.group(2), m.group(3)))
    return funcs
fw = load(sys.argv[1]); rom = load(sys.argv[2])
allf = dict(fw); allf.update({k: v for k, v in rom.items() if k not in allf})
byaddr = {v["addr"]: k for k, v in allf.items()}
def frame(f):
    for a, op, args in allf[f]["ins"][:40]:
        m = re.match(r'(?:c\.)?addi(?:16sp)?\s+sp,\s*sp,\s*(-\d+)', op + " " + args)
        if m: return -int(m.group(1))
    return 0
def calls(f):
    out, ind = set(), []
    regs = {}
    for a, op, args in allf[f]["ins"]:
        if op == "lui":
            r, v = [x.strip() for x in args.split(",")[:2]]
            regs[r] = int(v, 16) << 12
        elif op in ("jal", "call") or (op == "j" and False):
            m = re.search(r'<([^>+]+)>', args)
            if m and m.group(1) in allf and ("ra" in args or op == "call" or op == "jal"):
                out.add(m.group(1))
        elif op == "jalr":
            m = re.match(r'(?:ra,)?\s*(-?\d+)\((\w+)\)', args) or re.match(r'(\w+)$', args)
            m2 = re.match(r'(-?\d+)\((\w+)\)', args.replace("ra,", ""))
            if m2 and m2.group(2) in regs:
                t = regs[m2.group(2)] + int(m2.group(1))
                if t in byaddr: out.add(byaddr[t])
                else: ind.append("%08x->%08x(unknown)" % (a, t))
            else:
                ind.append("%08x:%s" % (a, args))
        elif op in ("auipc",):
            pass
    return out, ind
memo = {}
def depth(f, stack=()):
    if f in memo: return memo[f]
    if f in stack: return (0, [f + "(recursion)"])
    best = (0, [])
    c, ind = calls(f)
    for g in c:
        d = depth(g, stack + (f,))
        if d[0] > best[0]: best = d
    r = (frame(f) + best[0], [f + "(%d)" % frame(f)] + best[1])
    memo[f] = r
    return r
for e in sys.argv[3:]:
    d, path = depth(e)
    print("%s: %d bytes: %s" % (e, d, " > ".join(path)))
    c, ind = calls(e)
