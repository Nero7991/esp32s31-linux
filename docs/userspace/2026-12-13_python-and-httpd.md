# Python trial and a web server in the radio image (2026-12-13)

Board: Waveshare ESP32-S31-Zero, XIP radio kernel build #59, 32 MB memory, joined to Wi-Fi.

## Web server: busybox httpd, in the image

- `board/radio/busybox.fragment` enables `httpd` (CGI, ranges, basic auth), `tar` with gzip
  and `nc`. `configs/radio-xip-usb-console.fragment` points Buildroot at it.
- `/usr/bin/s31web` (from inittab) serves `/tmp/www` on port 80. The root filesystem is
  read-only, so the document root is on the RAM disk and is filled from `/usr/share/s31web`
  at every boot. Files copied there (`scp -O <file> root@<addr>:/tmp/www/`) are lost at reboot.
- `/cgi-bin/status` prints uptime, load, memory, chip temperature and Wi-Fi signal.
- No TLS, no login. It listens on every interface from boot.
- Root filesystem: 3,399,680 bytes of the 4 MiB window (was 3,387,392).

Checked from the workstation after flashing the rootfs slot only: index 200 in 0.12 s,
status page correct, a missing file 404, a `..` path 400.

`tools/http/s31httpd.c` (the hand-written server used before this) is still in the repo; it is
not in the image.

## Python: CPython 3.12.9 from the RAM disk

CPython does not fit the radio image's 4 MiB rootfs window (11.3 MB on disk). For the trial
the interpreter, `libpython` and the standard library of the hello-python build
(`src/buildroot/output/target`) were copied to `/tmp/py` over ssh and run with
`PYTHONHOME=/tmp/py LD_LIBRARY_PATH=/tmp/py/lib`.

| Measure | Result |
|---|---|
| Copy, 12 MB uncompressed tar over ssh | 30 s |
| Copy, 4.5 MB gzip over scp | 11.6 s (the image had no gzip in `tar` then) |
| RAM disk used | 11.7 of 14.9 MB |
| MemAvailable before / with Python on the RAM disk | 24.3 / about 11 MB |
| `python3 -c pass` | 1.7 to 1.8 s (1.4 s with `-S`) |
| `import json, socket, http.server, re, struct` | 8.1 s including startup |
| Loop, 200,000 iterations of `s += i*i` | 2.33 s |
| `sorted()` of 50,000 with a key function | 0.58 s |
| Dict of 50,000 string keys | 2.16 s |
| SHA-256 of 4 MB | 1.20 s |
| `python3 -m http.server --bind 0.0.0.0`: time to listening | 10.2 s |
| Small file request from the workstation | 0.18 to 0.25 s |
| 500 kB download | 2.81 s (1.42 Mbit/s); the C server did the same file in 2.60 s |
| Server process memory | VmRSS 9.6 MB |

What does not work in this build:

- `python3 -m http.server` without `--bind 0.0.0.0` fails with "Address family not supported":
  it asks for an IPv6 socket and the kernel has no IPv6.
- `ssl`, `ctypes`, `sqlite3`, `zlib` and `resource` are not built in the hello-python
  configuration (no OpenSSL, libffi use, SQLite or zlib selected there).

Not measured: the same figures with Python in the rootfs instead of the RAM disk (page cache
instead of tmpfs, so more free memory but reads from flash), anything with third-party
packages, long-running scripts.

## What it would take to have Python in the image

The rootfs window is 4 MiB because the SPL maps only the first 16 MB of flash and the kernel
slot takes 7 MiB of it. Python needs about 4 MB more compressed. That means mapping the rest
of the 32 MB flash in the SPL and moving the rootfs slot, which changes the boot chain.

Followed up the same day in `docs/boot/2026-12-13_flash-32mb.md`: the limit is in the SPL
(256 mapped pages and 3-byte address reads), the fix is prepared and was tried on the
running board over JTAG, and the figures for Python from the flash instead of the RAM disk
are there.

## RESULT: Python in the root filesystem (2026-12-14)

With the SPL that maps the whole flash (`docs/boot/2026-12-13_flash-32mb.md`) the radio image
built in `src/out-radio-32m` carries CPython 3.12.9 with `ssl` (OpenSSL 3.4.1), `sqlite3`,
`zlib` and `ctypes`, and boots as `/`. Measured over ssh on that image:

| Measure | Result |
|---|---|
| `python3 -c pass` | 2.92 s first run after boot, then 1.70 and 1.83 s |
| `import json, socket, http.server, re, struct` | 10.3 s including startup |
| `import ssl` and print the OpenSSL version | 4.7 s |
| `sqlite3`: in-memory table, insert, select | 3.0 s |
| `zlib` compress and a `ctypes` call into libc | 2.5 s |
| `urllib.request` fetch of the board's own `/cgi-bin/status` | 10.6 s including startup (after the loopback fix) |
| MemAvailable after these runs | 23.9 MB |

The first try of the `urllib` fetch failed after 20 s: `lo` was down in this image. Fixed in
the inittab.

Not measured: TLS connections to outside hosts (the image has no CA certificates checked),
`pip` (ensurepip is removed to make the image fit), long-running scripts.
