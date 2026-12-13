# Wi-Fi drops for 10 to 20 s at the access point's hourly group rekey when an upload is running (2026-12-13)

**Status: root-caused, fixed in the payload, seen working at two rekeys.** Found during the
soak of `docs/radio/soak-wifi-bt-2026-12-13.md`. Raw captures:
`docs/logs/2026-12-13_hw-bt-controller-stall.txt`, sections 4 to 6.

## The question

During the Wi-Fi and Bluetooth soak of 2026-12-13 (Waveshare ESP32-S31-Zero N32R32, XIP radio
kernels `#52` and `#55`, WPA2-PSK/CCMP network, power save off) the board left the network
twice, each time at xx:09:40 local time, with `glue: supplicant deauthenticates, reason 1`
in the kernel log and nothing wrong with the signal (-15 dBm). The workstation's ping had no
answer for 19 s and 18.5 s; `s31wifi` rejoined by itself. Why does the supplicant leave?

## The answer

The access point renews the group key once an hour (at xx:09:40 here; the workstation's own
supplicant logs "Group rekeying completed" at the same second). The station must answer with
one EAPOL-Key frame. The supplicant hands that frame to `esp_wifi_internal_tx()`, which
returned `ESP_ERR_NO_MEM` (0x101): all of the Wi-Fi library's transmit buffers held data
frames of a running TCP upload. The supplicant treats a frame it could not send as fatal and
deauthenticates with reason 1.

This is a consequence of the throughput work of 2026-12-12: the kernel's data thread now
waits for a free transmit buffer and retries instead of dropping the frame as ESP-IDF's lwIP
glue does, so an upload keeps the buffers full ("waits for a buffer" grows by about 1700 a
minute in the soak). Under ESP-IDF the same call can fail the same way, but the buffers are
rarely all in use for long.

Fix (payload, `glue/supp/s31_supp.c` and `s31w_tx()` in `glue/s31_glue.c`, kernel build
`#56`): an EAPOL-Key frame that finds no buffer is kept, the supplicant is told it was sent,
and the data thread sends it before the next data frame (it calls `s31w_tx()` again every
few hundred microseconds while it waits for a buffer). At the next two rekeys under an
upload the frame was held and went out 12 and 9 ms later; the rekeys completed and nothing
dropped.

## Procedure

1. **Notice the time.** Both disconnects were at xx:09:39 or :40, an hour or two apart, and
   the `supplicant:` statistics line showed one more EAPOL-Key frame received just before.
   The first (`#52`, 07:09:40) happened during a Bluetooth reproducer with traffic and a
   process loop, which pointed at load, not at Bluetooth. Isolates: a periodic event of the
   access point from a radio fault.
2. **Log the reason.** The supplicant calls the library through four wrappers in
   `s31_supp.c`; the transmit wrapper returned the library's error without recording it.
   One line added (`EAPOL-Key frame of N bytes not sent: code`), built into `#55`.
   Isolates: which of the calls of a rekey fails (transmit, key install, or the supplicant's
   own check of the message).
3. **Run the soak across the next rekeys** (phase a: a 2 MB download and a 531 kB upload
   every 15 s). 08:09:40: passed. 09:09:40: `not sent: 257 (0x101)`, then the
   deauthentication. Isolates: the cause, and that it needs an upload at that moment.
4. **Find who can wait.** `wpa_sm_rx_eapol()` is called by the library from the Wi-Fi task
   (`wpa_cb->wpa_sta_rx_eapol`, ESP-IDF `esp_wpa_main.c`), and the Wi-Fi task is what frees
   transmit buffers, so a retry loop inside the wrapper cannot work. The data thread already
   waits and retries for data frames; the held frame rides on that.
5. **Test at a real rekey with the buffers full.** An upload loop was started on the board
   50 s before 11:09:40 and again before 12:09:40 and ran through each (`#56`). 10:09:40
   had passed without needing the new path (a buffer was free).

## Evidence

Kernel `#55`, soak phase a, 09:09:40 (board uptime in brackets):

```
[ 6711.118483] s31radio: glue: EAPOL-Key frame of 113 bytes not sent: 257 (0x101)
[ 6711.118812] s31radio: glue: supplicant deauthenticates, reason 1
[ 6711.119030] s31radio: wifi: state: run -> init (0x100)
[ 6711.134375] s31radio: cfg80211: disconnected: reason 1 (802.11 reason code), signal -15 dBm, reported to cfg80211 as reason 1, from the access point
[ 6715.791470] s31radio: glue: esp_wifi_connect 0 (0x0), WPA2-PSK (psk), join allowed
[ 6720.693588] s31radio: wifi: state: assoc -> run (0x10)
[ 6720.743587] s31radio: cfg80211: connected after 4976 ms: channel 6, association id 18, 1 frames heard, bss from the search, security WPA, port authorized
```

Workstation ping: last reply 09:09:38, next 09:09:57 (18.5 s). The soak cycle that contained
it finished its transfers (TCP rode it out; the upload of that cycle measured 189 kbit/s).
The JTAG capture the watchdog took at 09:09:52 shows both CPUs idle (the station was waiting
for `s31wifi`'s next search).

Kernel `#56`, 11:09:40, upload loop running:

```
[ 6159.347840] s31radio: glue: EAPOL-Key frame of 113 bytes found no transmit buffer, held for the data thread
[ 6159.359741] s31radio: glue: held EAPOL-Key frame sent after 11970 us (1 held, 1 sent late, 0 dropped)
[ 6205.062282] s31radio: cfg80211: stat: events connected 1 disconnected 0 (stale 0, lost 0, pending 0), last reason 0, frames heard while connecting 1
[ 6205.063212] s31radio: cfg80211: stat: supplicant: wpa_sta_connect calls 1 (refused by the join lock 0), EAPOL-Key frames received 4, sent 4, keys installed 4, handshakes completed 3
```

Workstation ping across it: every second answered, 20 to 810 ms (the upload).

Kernel `#56`, 12:09:40, power save on, upload loop running:

```
[ 9759.416025] s31radio: glue: EAPOL-Key frame of 113 bytes found no transmit buffer, held for the data thread
[ 9759.425409] s31radio: glue: held EAPOL-Key frame sent after 9425 us (2 held, 2 sent late, 0 dropped)
[ 9784.971462] s31radio: cfg80211: stat: events connected 1 disconnected 0 (stale 0, lost 0, pending 0), last reason 0, frames heard while connecting 1
[ 9784.971963] s31radio: cfg80211: stat: supplicant: wpa_sta_connect calls 1 (refused by the join lock 0), EAPOL-Key frames received 5, sent 5, keys installed 5, handshakes completed 4
```

All group rekeys of the day while the board was joined:

| Time | Kernel | Load at that moment | Result |
|---|---|---|---|
| 06:09:40 | `#47` | idle | completed |
| 07:09:40 | `#52` | Bluetooth scan cycles, download and upload loop, process loop | deauthenticated, reason 1 (error not logged); ping gap 19 s |
| 08:09:40 | `#55` | soak phase a | completed |
| 09:09:40 | `#55` | soak phase a, upload | `0x101`, deauthenticated; ping gap 18.5 s |
| 10:09:40 | `#56` | continuous download and upload, hci0 cycles | completed, a buffer was free |
| 11:09:40 | `#56` | upload loop | held 12 ms, completed |
| 12:09:40 | `#56` | soak phase d (power save on), upload loop | held 9 ms, completed |

## Measured and REJECTED (do not retry)

- **"The Bluetooth work caused it."** The second occurrence was on the production build
  with no reproducer running, and the error is a transmit buffer shortage. The first
  happened during a Bluetooth test only because that test ran an upload.
- **"A wrong key or a failed check of the access point's message."** Keys installed and
  handshakes completed count up normally at every other rekey; the failing call is the
  transmit.
- **"Wait and retry inside the transmit wrapper."** Not tried, because it cannot work: the
  caller is the Wi-Fi task, which is what frees the buffers.
- **The radio heap** ("internal SRAM exhausted" lines before both events): those lines come
  with every upload. `0x101` is also what the data thread gets for every data frame it has
  to wait for, about 1650 times a minute in the soak, far more often than the heap lines
  appear; it is the library's answer when its transmit buffers are all in use.

## Measurement traps hit

- **The soak script's `disc` column stayed 0 through a disconnect.** It parsed the word
  "disconnects" from a statistics line that does not contain it. Fixed (it reads
  `events connected N disconnected N` now); phase a's column is wrong, the kernel's own
  counter said 1.
- **The first occurrence was nearly filed under the Bluetooth stall** it happened next to.
  The time of day is what separated them.

## Open, not yet answered

- Seen working at two rekeys. A pairwise rekey (the 4-way handshake repeated by the access
  point) under load takes the same path for its second and fourth message; for the fourth,
  the supplicant installs the new pairwise key right after "sending", so a held frame could
  go out under the new key and be rejected. Not tested (this access point does not rekey
  the pairwise key). The result would be what happened before the fix, a disconnect.
- With no data traffic at all a held frame waits for the next outgoing frame of any kind,
  or is dropped after 1 s; then the access point's repeat of its message gets a new answer.
  Not exercised: without traffic the buffers are not full.
- Whether the library's transmit buffers should be kept from filling completely (a reserve
  for management of this kind) was not looked at. `esp_wifi_internal_tx` offers no priority.
