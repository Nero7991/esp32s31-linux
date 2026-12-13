#!/usr/bin/env python3
"""Turn a /proc/s31prof dump (debug kernel) into a per-function table.

Usage: s31prof-report.py <samples file> <System.map> [--ps <ps output>] [--top N]
                         [--cpu N] [--pid N] [--callers SYMBOL]

Sample lines are "cpu pc ra pid" in hex (pid decimal); pc bit 0 set means user
mode. Addresses outside the kernel text are grouped by region (mask ROM,
internal SRAM, modules, user). --callers lists the functions that the return
address points into for samples inside SYMBOL.
"""
import bisect
import collections
import sys


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        print(__doc__)
        sys.exit(2)
    opt = {"--top": "40"}
    i = 2
    while i < len(a):
        opt[a[i]] = a[i + 1]
        i += 2
    syms = []
    for line in open(a[1]):
        p = line.split()
        if len(p) == 3 and p[1] in "tTwW":
            syms.append((int(p[0], 16), p[2]))
    syms.sort()
    addrs = [s[0] for s in syms]
    etext = max(addrs)

    def name(pc):
        if pc & 1:
            return "[user]"
        if 0x2fc00000 <= pc < 0x30000000 or 0x40000000 <= pc < 0x40100000:
            return "[rom %08x]" % (pc & ~0xfff)
        if pc < addrs[0] or pc > etext + 0x10000:
            return "[%08x]" % (pc & ~0xffff)
        return syms[bisect.bisect_right(addrs, pc) - 1][1]

    names = {}
    if "--ps" in opt:
        for line in open(opt["--ps"]):
            p = line.split()
            if p and p[0].isdigit():
                names[int(p[0])] = " ".join(p[2:])[:24]
    per_cpu = collections.defaultdict(collections.Counter)
    per_pid = collections.defaultdict(collections.Counter)
    callers = collections.Counter()
    for line in open(a[0]):
        p = line.split()
        if len(p) != 4:
            continue
        cpu, pc, ra, pid = int(p[0]), int(p[1], 16), int(p[2], 16), int(p[3])
        if "--cpu" in opt and cpu != int(opt["--cpu"]):
            continue
        if "--pid" in opt and pid != int(opt["--pid"]):
            continue
        n = name(pc)
        per_cpu[cpu][n] += 1
        per_pid[cpu][pid] += 1
        if opt.get("--callers") == n:
            callers[name(ra)] += 1
    top = int(opt["--top"])
    for cpu in sorted(per_cpu):
        tot = sum(per_cpu[cpu].values())
        print(f"cpu{cpu}: {tot} samples")
        print("  by thread:")
        for pid, c in per_pid[cpu].most_common(12):
            print(f"    {100.0 * c / tot:5.1f} %  pid {pid} {names.get(pid, '')}")
        print("  by function:")
        for n, c in per_cpu[cpu].most_common(top):
            print(f"    {100.0 * c / tot:5.1f} %  {n}")
    if callers:
        tot = sum(callers.values())
        print(f"callers (return address) of {opt['--callers']}: {tot} samples")
        for n, c in callers.most_common(top):
            print(f"    {100.0 * c / tot:5.1f} %  {n}")


if __name__ == "__main__":
    main()
