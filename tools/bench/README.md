# Benchmarks used for the performance investigations

Small static programs for the target. Build with the Buildroot toolchain:

    src/buildroot/output/host/bin/riscv64-esp-linux-musl-gcc -O2 -static -s -o s31bench s31bench.c

Copy the binaries into `<output>/target/usr/bin/` and rerun `make` to get them into the root
filesystem (pushing files over the USB console is unreliable, see `scripts/push-file.py`).

- `s31bench.c`: CPU spin, aligned and misaligned access, memory, division, atomics, syscalls, libc.
- `s31bench2.c`: malloc, mmap, page faults, fork, exec, pipes, with page-fault counts.
- `s31mm.c`: one workload per run (`spin getppid mmap fault fork pipe`), for A/B comparisons.
- `runstat.sh`: runs `s31mm` workloads around the `/proc/s31cachestat` debug file.
- `s31memprobe.c`: memory tests. `dev <phys> <size> [rounds]` writes address, complement and
  walking patterns to a physical range through `/dev/mem` (only for memory the kernel does not
  use), `anon <MiB> [rounds]` allocates and verifies and counts its pages above `0x51000000`,
  `read <phys> <size> [reps]` times a sequential read, `sum <phys> <size>` prints one hash per
  page (to compare a non-XIP kernel's text in memory with the Image file).

- `s31cpu.c`: `s31cpu <command>` runs a command and prints the CPU share per CPU and per
  thread and the interrupt rates meanwhile (tick samples; `s31cpu -s <seconds>` just
  watches). Not in the root filesystem; copy it to `/tmp`.
- `s31prof-report.py`: turns a `/proc/s31prof` dump (kernel branch
  `esp32s31-zero/debug-radio-prof`) into a per-function table with `System.map`.

The radio image builds the first five into `/usr/bin` (`board/radio/post-build.sh`).
`scripts/boot-time.py <port> [runs]` measures reset to shell prompt.

Results: `docs/debugging/2026-12-11_userspace-slow-xip-icache.md`,
`docs/boot/2026-12-12_psram-32mb-and-nonxip-result.md`,
`docs/debugging/2026-12-12_wifi-throughput.md`.
