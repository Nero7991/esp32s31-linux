# Benchmarks used for the performance investigations

Small static programs for the target. Build with the Buildroot toolchain:

    src/buildroot/output/host/bin/riscv64-esp-linux-musl-gcc -O2 -static -s -o s31bench s31bench.c

Copy the binaries into `<output>/target/usr/bin/` and rerun `make` to get them into the root
filesystem (pushing files over the USB console is unreliable, see `scripts/push-file.py`).

- `s31bench.c`: CPU spin, aligned and misaligned access, memory, division, atomics, syscalls, libc.
- `s31bench2.c`: malloc, mmap, page faults, fork, exec, pipes, with page-fault counts.
- `s31mm.c`: one workload per run (`spin getppid mmap fault fork pipe`), for A/B comparisons.
- `runstat.sh`: runs `s31mm` workloads around the `/proc/s31cachestat` debug file.

Results: `docs/debugging/2026-12-11_userspace-slow-xip-icache.md`.
