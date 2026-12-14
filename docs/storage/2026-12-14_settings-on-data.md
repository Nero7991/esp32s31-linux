# Settings on /data: SSH host key, extra login keys, Wi-Fi network

Date: 2026-12-14. Kernel `#44`, boot chain with the stage 2 OpenSBI, root filesystem of
`src/known-good-32m-nonxip-5/`. Only the root filesystem slot (`0xC00000`) changed.

## What changed

`/data` (JFFS2 on the top 4 MiB of the flash, `docs/storage/2026-12-14_flash-write-stage2-prep.md`)
now holds settings that survive a new image. The image's own copies stay as the fallback,
so a board with an empty or unmountable `/data` behaves as before.

| Setting | On /data | Fallback in the image | Tool |
|---|---|---|---|
| SSH host key | `/data/ssh/dropbear_host_key`, copied from the image on the first boot with a writable `/data` | `/etc/dropbear_host_key` | none |
| Login keys for root | `/data/ssh/authorized_keys`, added to the image's keys | `/root/.ssh/authorized_keys` | `s31keys add < key.pub`, `list`, `clear` |
| Wi-Fi network | `/data/s31wifi.conf` (name and derived key, mode 600) | `/etc/s31wifi.conf` | `s31wifi-set <name>`, `--clear`, `--status` |

- `s31sshd` and `s31wifi` wait up to 20 s for `/run/s31data.status` (the mount runs in the
  background) and then start with whatever is there.
- `/root` is on the read-only image: the key list dropbear reads is built on a small RAM
  disk mounted over `/root/.ssh` (`s31keys rebuild`, at every start of `s31sshd`).
- `s31wifi-set` asks for the passphrase without echo and stores only the key derived from
  it (PBKDF2-SHA1, 4096 rounds). The new settings are used at the next connect.
- If the network of `/data` cannot be joined six times in a row, `s31wifi` tries the
  image's network once and then `/data`'s again. `/run/s31wifi.status` names the source,
  `(data)` or `(image)`.

## Tested on the board

| Test | Result |
|---|---|
| First boot of the new root filesystem | `/data/ssh/dropbear_host_key` created, equal to the image's; dropbear runs with `-r /data/ssh/dropbear_host_key`; joined from the image's settings; httpd 200 |
| `s31keys add` with a fresh ed25519 key | login with that key at once, and again after a reboot; `s31keys list` shows the image's key and the added one |
| The image's network copied to `/data/s31wifi.conf` on the board, reboot | status `connected ... (data)` |
| A network that does not exist stored with `s31wifi-set`, reboot | six failed attempts, then `connected ... (image)`; ssh back 207 s after the reboot command |
| `s31wifi-set --clear`, `s31keys clear` | `/data` holds `boots` and `ssh/dropbear_host_key` only |

Not tested: `s31wifi-set` with a real second network (joining another network needs the
owner); a passphrase typed at a terminal (the test piped it); `/data` full or mounted
read only while a tool writes; a host key generated on the board (the image's is copied).

## Notes

- The host key on `/data` now wins over a new image's key. To give a board a new identity,
  remove `/data/ssh/dropbear_host_key` and reboot.
- A flash dump now holds the settings in two places (root filesystem slot and the storage
  region). Dumps stay in `out/backup/`.
