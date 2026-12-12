# Bluetooth controller port study (for radio stage 6)

Written 2026-12-12 from the sources of ESP-IDF master `2ef4b3a9` (paths below are relative to
that tree unless they start with `tools/` or `src/`), from link experiments with the libraries
it pins (`esp32s31-bt-lib` `0db451f4`, `esp-phy-lib` `65cc4d05`, `esp-coex-lib` `5c9ffdea`),
and from two things that were run on the board: the ESP-IDF reference (`stage0-ble.md`) and
the first kernel bring-up (`stage6a-bt-controller-in-kernel.md`). Each claim says which of the
three it rests on. Only the Bluetooth LE controller was studied; Classic is linked nowhere.

## 1. What this chip's controller is

The S31 does not use the controller layout of the C2/C6/H2 generation
(`components/bt/controller/esp32c6/bt.c` plus `porting/npl`, with most of the link layer in
ROM). It uses the new dual-mode layout, selected by `CONFIG_BT_DUAL_MODE_ARCH`
(`components/bt/porting_btdm/Kconfig.in`):

| Part | Where | Form |
|---|---|---|
| Controller entry points (`esp_bt_controller_init/enable/disable/deinit`) | `components/bt/controller/esp32s31/bt.c` (389 lines) | source |
| Feature dispatch tables ("brokers") | `components/bt/controller/esp32s31/btdm_broker.c` (1001 lines, generated, "do not modify") | source |
| OS layer, memory pools, low power, coexistence, logging glue | `components/bt/porting_btdm/controller/btdm_common/src/` | source |
| BLE stack glue, msys buffers | `components/bt/porting_btdm/controller/ble/src/ble.c`, `ble_msys.c` | source |
| HCI transport and command dispatch | `components/bt/porting_btdm/transport/` | source |
| BLE link layer | `components/bt/controller/lib_esp32s31/esp32s31-bt-lib/libble_app.a` (239 objects) | binary |
| Common scheduler, HCI core, task, sleep, HAL | same directory, `libbtdm_common.a` (36 objects) | binary |
| Classic link layer | same directory, `libbredr_app.a` (162 objects) | binary, not used here |
| Bluetooth baseband | `components/esp_phy/lib/esp32s31/libbtbb.a` | binary |
| PHY, coexistence | `libphy.a`, `libcoexist.a` | binary, already in the payload for Wi-Fi |
| Public header | `components/bt/include/esp32s31/include/esp_bt.h` | source |

There is no Bluetooth code in the mask ROM for this chip: `components/esp_rom/esp32s31/ld/`
has no `rom.ble` or `rom.bt` script, and the link experiments resolve only eleven libc, libgcc
and PHY names from ROM (section 3). The `r_` prefix on library functions is a naming habit
here, not "ROM".

The init order is in `bt.c`: `btdm_broker_init`, `ble_osal_elem_calc`,
`btdm_osal_elem_mempool_init`, `btdm_log_init`, `btdm_external_init`, `btdm_coex_init`
(`coex_init()`), `btdm_lp_enable_clock` (modem clocks, MAC reset, low-power clock source),
`r_btdm_task_init`, `btdm_lp_init`, `ble_stack_init` (`r_ble_controller_init`, duplicate
filter, msys, public address from eFuse, `r_base_stack_initEnv`), `hci_transport_init`.
Enable: `btdm_lp_reset(true)` (`esp_phy_enable(PHY_MODEM_BT)`, `esp_btbb_enable()`),
`btdm_coex_enable` (`coex_enable()`), `ble_stack_enable`, `r_btdm_task_enable` (creates the
controller task).

## 2. Libraries and sizes

Controller-only, BLE-only configuration (`tools/idf-bt-hci-ref/sdkconfig.defaults`:
`CONFIG_BT_CONTROLLER_ONLY`, `CONFIG_BTDM_CTRL_MODE_BLE_ONLY`, everything else default).

| Measure | text | data | bss | Source |
|---|---|---|---|---|
| The three Bluetooth archives alone, sections reachable from what the porting layer calls (206 entry symbols) | 261277 | 33 | 333 | `ld -r --gc-sections` experiment; 105 of 239 objects of `libble_app.a`, 20 of 36 of `libbtdm_common.a`, 2 of `libbtbb.a` |
| Same plus the fifteen porting sources, plus the parts of `libphy.a` and `libcoexist.a` they reach | 287472 | 827 | 429 | same experiment |
| Growth of the kernel payload when Bluetooth was added to the Wi-Fi payload | +278414 | +248 | +512 | `tools/radio-payload/build.sh`, 537856/7080/18309 to 816270/7328/18821 |
| ESP-IDF image, per archive | `libble_app.a` 217.3 KB, `libbtdm_common.a` 22.2 KB, `libbt.a` (porting, no host) 12.1 KB, `libbtbb.a` 4.2 KB | | | `idf_size --archives` on `src/idf-apps/bt-hci-ref` |

In ESP-IDF 8.9 KB of `libble_app.a` and 6.7 KB of `libbtdm_common.a` are placed in internal
RAM (sections `.iram1`, `.iram_adv_fast_tx*`, `.iram_btslp`, `.iram_high_perf`, `.iram_sleep*`,
`.iram_single_sleep`, `.critical_iram`, `.coexiram`): interrupt paths and code that runs
around sleep. Under Linux they execute from flash like the rest (`tools/radio-payload/sections.lds`).

xipImage with both radios: 5064460 bytes (4777740 before), in a 7 MiB slot.

## 3. What the controller needs from outside, by provider

Method: link the archives alone and list the symbols relocations still need, then link with
the porting sources and list again (`ld -r --gc-sections`, `objcopy --strip-unneeded`, `nm -u`,
the same method `build.sh` uses).

**Trap that decides the method: the libraries carry weak default definitions of their whole
porting interface.** `nm` on the archives shows `W wr_btdm_osal_*`, `W wr_btdm_coex_*` and so
on. A link without the porting sources succeeds and reports nothing missing; the defaults are
then what runs. 57 weak symbols are reachable; the porting sources override 55 of them with
strong definitions (the other two, `sym_ble_...` and `sym_cte_...`, are internal). Check for
`T`, not for "no undefined", when a porting file is replaced.

### 3.1 Interface the binary libraries expect (weak in the library, strong in the porting layer)

| Group | Count | Names | Provided by |
|---|---|---|---|
| OS layer | 35 | `wr_btdm_osal_eventq_*` (7), `_event_*` (7), `_callout_*` (9), `_mutex_*`, `_sem_*`, `_time_*`, `_hw_enter_critical/exit_critical/is_in_critical`, `_task_create/delete`, `_intr_alloc/free`, `_malloc/free`, `_read_efuse_mac`, `_rand`, `_ets_delay_us` | `btdm_common/src/btdm_osal_freertos.c`; interface in `btdm_common/include/btdm_osal.h` |
| Coexistence | 8 | `wr_btdm_coex_schm_status_bit_set/clear`, `_schm_register_btdm_callback`, `_schm_interval_get`, `_schm_curr_period_get`, `_schm_curr_phase_get`, `_register_wifi_channel_change_callback`, `_wifi_channel_get` | `btdm_common/src/btdm_coex.c`, thin wrappers over `libcoexist.a` |
| Logging and assertions | 11 | `wr_btdm_log_internal_x0..x3`, `_hex`, `_set_flags`, `_reset_flags`, `wr_btdm_assert`, `wr_btdm_compressed_assert_x0..x2` | `btdm_common/src/btdm_log.c` |
| Baseband table | 1 | `wr_btdm_external_bb_get_tx_pwr_table` | `btdm_common/src/btdm_external.c`, calls `bt_bb_get_tx_pwr_table` in `libbtbb.a` |

### 3.2 Undefined in the libraries (no default)

| Group | Names | Provided by |
|---|---|---|
| Broker tables | `_adv_`, `_base_`, `_btdm_coex_`, `_btdm_hci_`, `_btdm_sched_`, `_btdm_sleep_`, `_btdm_task_`, `_conn_`, `_nrtIsr_`, `_perAdv_`, `_sync_linear_broker_flash`, and `_btdm_hal_`, `_btdm_sched_`, `_btdm_sleep_linear_broker_ram` | `controller/esp32s31/btdm_broker.c`: arrays of hook functions (`brk_sym_<module>_<hash>`) that the library walks to dispatch between its modules; which hooks exist follows the sdkconfig |
| Memory pools | `e_btdm_mempool_init`, `_ext_init`, `_ext_register_cb`, `_deinit`, `_clear`, `_flags_set`, `_free_blocks_num`, `e_btdm_memblock_get/put/from` | `btdm_common/src/btdm_mempool.c` (fixed-block pools over `btdm_osal_malloc`) |
| Modem clock hook | `e_btdm_lp_modem_clock_set` | `btdm_common/src/btdm_lp.c` |
| Key generation | `wr_base_registry_genEccKeyPair`, `wr_base_registry_genEcdhKey` | `ble/src/ble.c`; **both return -1 at this commit**, so the controller cannot serve LE Read Local P-256 Public Key and LE Generate DHKey |
| PHY | `phy_param`, `phy_printf`, and through `btbb_init.c` `bt_bb_v2_init_cmplx` | `libphy.a`, `libbtbb.a`, the payload's log hook |
| Mask ROM | `memcpy`, `memset`, `memmove`, `memcmp`, `abs`, `printf`, `__ctzsi2`, `__ctzdi2`, `__popcountsi2`, `__udivdi3`, `phy_get_data_sat` | ROM addresses from `esp32s31.rom*.ld` |

### 3.3 What the porting sources need in turn

These are ordinary ESP-IDF services. On Linux they are what has to be written; the column says
what the kernel payload does now (stage 6a).

| Needed by | Service | Stage 6a provider |
|---|---|---|
| `btdm_osal_freertos.c` | FreeRTOS: `xQueueGenericCreate`, `xQueueGenericSend`, `xQueueGenericSendFromISR`, `xQueueGiveFromISR`, `xQueueReceive`, `xQueueReceiveFromISR`, `xQueueSemaphoreTake`, `uxQueueMessagesWaiting(FromISR)`, `xQueueIsQueueEmptyFromISR`, `vQueueDelete`, `xQueueCreateMutex`, `xQueueTakeMutexRecursive`, `xQueueGiveMutexRecursive`, `xQueueCreateCountingSemaphore`, `xTaskCreatePinnedToCore`, `vTaskDelete`, `vPortYieldFromISR`, critical sections, `xPortInIsrContext` | `tools/radio-payload/glue/bt/s31_bt_rtos.c` on the existing kernel imports (`s31k_queue_*`, `s31k_mutex_*`, `s31k_task_*`, `s31k_crit_*`); a semaphore is a queue of one-byte items |
| same | `esp_timer_create/start_once/stop/delete/is_active/get_expiry_time/get_time` (every callout is an esp_timer, `BTDM_OSAL_USE_ESP_TIMER` is forced to 1) | `glue/s31_glue.c`, `s31k_timer_*` (kernel hrtimer, callback in the radio timer thread) |
| same | `esp_intr_alloc`, `esp_intr_free`, `esp_ipc_call_blocking` | `s31_bt_rtos.c`: one kernel interrupt number per source |
| same | `heap_caps_malloc(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA)`, `heap_caps_free` | internal SRAM pool only (`s31k_malloc(size, 1)`) |
| same | `esp_read_mac(ESP_MAC_BT)`, `esp_random` | eFuse base address + 1 (two universal addresses per chip), `s31k_rand` |
| `btdm_lp.c` | `modem_clock_module_enable/disable`, `modem_clock_module_mac_reset`, `modem_clock_select_lp_clock_source`, `modem_clock_deselect_lp_clock_source` | ESP-IDF's `modem_clock.c`, already in the payload |
| same | `esp_phy_enable/disable(PHY_MODEM_BT)`, `esp_phy_modem_init/deinit`, `esp_btbb_enable/disable` | ESP-IDF's `phy_init.c` (already there), `esp_phy/src/btbb_init.c` (added) |
| same | `rtc_clk_slow_src_get`, `esp_clk_tree_lp_slow_get_freq_hz`, `esp_clk_tree_src_get_freq_hz` | constants: RC_SLOW, 136000 Hz. Not measured on the board |
| `btdm_coex.c` | `coex_init`, `coex_enable`, `coex_disable`, `coex_schm_*`, `coex_register_wifi_channel_change_callback`, `coex_wifi_channel_get`, `coex_ble_idle_time_inform` | `libcoexist.a`, already linked |
| `bt.c` | `esp_register_shutdown_handler`, `esp_unregister_shutdown_handler` | no-ops |
| `btdm_log.c`, `hci_driver_standard.c` | `esp_rom_printf`, `esp_panic_handler_feed_wdts`, `esp_log_buffer_hex_internal`, `malloc`, `free`, `__assert_func` | kernel log, no-ops, kernel heap, kernel panic path |

The NimBLE porting layer (`npl`) is not involved when the controller is built without a host.
With `CONFIG_BT_NIMBLE_ENABLED` the same OS layer is shared: `ble.c` then adds the host's
needs to the element pools (`BLE_HOST_EV_COUNT` and friends) and
`transport/driver/vhci/hci_driver_nimble.c` replaces the VHCI driver.

## 4. Addresses the library hard-codes (the one real porting problem found)

Run on the board, root-caused: `docs/debugging/2026-12-12_bt-broker-selfcheck-internal-ram.md`.

- `r_btdm_broker_linear_selfcheck(table, is_ram)` in `libbtdm_common.a` tests
  `(address & 0xffc00000) == 0x2f000000`, that is "inside the 4 MiB window that holds internal
  SRAM". It requires "flash" tables outside the window, and "RAM" tables, their entry arrays
  and **every function listed in a RAM table** inside it. Under ESP-IDF the linker script
  puts those functions in IRAM. In the kernel the code runs from flash at `0xc02...` and
  static data sits at `0xc08...`, so `esp_bt_controller_init()` stops in an assertion
  (id 8366) before anything else happens.
- The library also stores pointers in compressed form: 169 instructions in the three
  Bluetooth archives load the constant `0x2f000000` (one in the whole Wi-Fi payload), most of
  them to build an address as `0x2f000000 | (field << 2)`, in the memory manager (`r_sym_memMgmt_*`), the scheduler
  (`r_sym_sched_*`) and `mac_rxbuf_init`. Any object referenced that way must be inside
  `0x2f000000..0x2f3fffff`. Heap blocks are (the payload serves the controller from internal
  SRAM only). Static data of the payload is not.

What stage 6a does: the self-check call is redirected at compile time to a format check
(`bt-sources.txt`), and nothing else. Init, enable, HCI and passive scanning work that way.
Whether any static object is ever compressed is **not settled**: a search of the disassembly
for "address of a data symbol, then shift right by 2 on the same register" found no site, which
is weak evidence (it does not follow pointers through calls).

The clean fix, not done: give the Bluetooth objects' `.data` and `.bss` (about 1.3 KB) a home
in internal SRAM. That takes an output section with an SRAM address in
`arch/riscv/kernel/vmlinux-xip.lds.S`, its load image inside the copied data area, a copy at
driver init, and a file-name pattern in `tools/radio-payload/sections.lds`. The functions
named in RAM broker tables cannot be moved to SRAM that way without also running code from
SRAM, so the redirected self-check stays in either case.

## 5. RAM, tasks, timers, interrupts

**RAM under ESP-IDF** (internal heap, `stage0-ble.md`): 26.8 KB after init, 31.3 KB after
enable (controller only), plus 6.9 KB for an observer-only NimBLE host.

**RAM under Linux** (internal SRAM pool of 131072 bytes, `stat:` lines of the driver):

| State | Used | Peak |
|---|---|---|
| Bluetooth only, after init | 36192 | |
| Bluetooth only, after enable | 36288 | 38112 |
| Wi-Fi started (station, no connection), no Bluetooth | 32240 | 32576 |
| Both, Wi-Fi up and scanning, Bluetooth scanning | 66448 to 68448 | 72096 |

More than ESP-IDF's figure because every block carries a 16-byte header and 16-byte rounding
(239 blocks) and the glue's own small objects come from the same pool. No allocation failed.
Sizes come from `esp_bt_controller_config_t` (`BT_CONTROLLER_INIT_CONFIG_DEFAULT`, values from
Kconfig): 10 ACL buffers of 517 bytes, 30 + 8 event buffers of 257 bytes, msys 12 x 256 and
24 x 320, 5 command buffers, 3 connections, 1 extended advertising instance, 1 periodic sync.
A scan-only build could be shrunk a lot through Kconfig; not tried.

**Tasks.** One: `btdm`, created in `r_btdm_task_enable`, 4096 bytes of stack requested,
priority `ESP_TASK_BT_CONTROLLER_PRIO` (23), pinned to `CONFIG_BT_CTRL_PINNED_TO_CORE`. It
blocks on an event queue (`wr_btdm_osal_eventq_get`) and runs events. HCI packets to the host
are delivered from this task. Under Linux it is a kernel thread on the radio CPU with a 16 KiB
kernel stack.

**Timers.** Callouts are one-shot esp_timers in milliseconds; expiry puts an event on the
task's queue (or calls the function directly when the callout has no queue). 15 timers exist
after init, 17 after enable. The link layer's own timing does not use them; it uses the
Bluetooth MAC's hardware timer and interrupt.

**Interrupts** (`wr_btdm_osal_intr_alloc`, always `ESP_INTR_FLAG_LEVEL3`; seen on the board in
both environments):

| Source | Number | Allocated | Count in three 10 s passive scans under Linux |
|---|---|---|---|
| `ETS_MODEM_LP_TIMER_INTR_SOURCE` | 127 | at init (`r_btdm_task_init` or `btdm_lp_init`) | 0 |
| `ETS_MODEM_BT_MAC_INTR_SOURCE` | 124 | at enable | 4534 (about one per received advertising packet) |
| `ETS_MODEM_BT_MAC_INT1_INTR_SOURCE` | 133 | by the controller task when it starts | 0 |

`ETS_MODEM_BT_BB` (125), `_BT_BB_NMI` (126), `_COEX` (128), `_BLE_TIMER` (129) and `_BLE_SEC`
(130) exist in `components/soc/esp32s31/include/soc/interrupts.h` and were not allocated in
this configuration. The kernel's interrupt matrix driver limited sources to 127; the chip has
170 (`ETS_MAX_INTR_SOURCE`), the limit is now 169.

Longest Bluetooth or Wi-Fi interrupt handler measured under Linux: 484 us.

**Register effects** in the dumped blocks are listed in `stage0-ble.md`. Under Linux the
modem registers reach the same values (`modem_syscon` clk_conf `7e601002`, clk_conf1 `00070080`
then `003fe080`, both power state words), with one difference in `modem_lpcon+0x18`: `0e`
after init where ESP-IDF has `0b`. Bit 0 is off and bit 2 on before Wi-Fi is used; with Wi-Fi
started it reads `0f` as under ESP-IDF. No effect seen.

## 6. HCI: what the controller exposes and how it maps to a Linux hci_dev

### 6.1 The interface at this commit

`bt.c` picks a transport from Kconfig: `HCI_TRANSPORT_VHCI` (`CONFIG_BT_CTRL_HCI_INTERFACE_USE_RAM`,
the default) or UART. `transport/src/hci_transport.c` registers itself with the library in
both directions:

- to the host: `r_ble_hci_trans_cfg_hs(evt_cb, acl_cb)` for BLE events and ACL data (an event
  is a library buffer freed with `r_ble_hci_trans_buf_free`, ACL data is a `struct ble_mbuf`
  chain), `btdm_hci_trans_register_tx` for events of the common part (`hci_driver_packet_t`);
- from the host: `btdm_hci_trans_rx(pkt)` for commands, `r_ble_hci_trans_hs_acl_tx(om)` for
  LE ACL data.

Below that sits a driver with three operations (`hci_driver_ops_t` in
`transport/include/esp_hci_driver.h`). For VHCI without a host stack it is
`transport/driver/vhci/hci_driver_standard.c`, which implements the classic three calls of
`esp_bt.h`:

```c
typedef struct esp_vhci_host_callback {
    void (*notify_host_send_available)(void);
    int (*notify_host_recv)(uint8_t *data, uint16_t len);
} esp_vhci_host_callback_t;
bool esp_vhci_host_check_send_available(void);     /* true whenever the controller is enabled */
void esp_vhci_host_send_packet(uint8_t *data, uint16_t len);
esp_err_t esp_vhci_host_register_callback(const esp_vhci_host_callback_t *callback);
```

Both directions carry H4 packets: one type byte (1 command, 2 ACL, 4 event, 5 ISO), then the
HCI packet. Properties read from that file:

- `esp_vhci_host_send_packet` copies the packet into a controller buffer before it returns
  (`btdm_hci_trans_buf_alloc` for commands, `ble_msys_get_pkthdr` + `ble_mbuf_append` for
  ACL). The caller keeps its buffer.
- **If the controller has no buffer it asserts** (`assert(pkt)`, `assert(om)`), it does not
  return an error, and `notify_host_send_available` is never called (that function body is
  under `#if 0`). The host must respect the controller's flow control: the command credit in
  Command Complete and Command Status events, and the ACL buffer count from LE Read Buffer
  Size.
- `notify_host_recv` is called from the controller task with a buffer that is only valid
  during the call (a `malloc` copy for LE events and ACL, the controller's own buffer for
  common events). Its return value is passed back but the buffer is freed either way.
- Registration is refused unless the controller is enabled.

There is no separate "newer transport callback" API at this commit beyond this driver table;
`hci_driver_nimble.c` and the UART drivers are other implementations of the same
`hci_driver_ops_t`. `transport/src/hci_cmd_proc.c` (1634 lines) is the HCI command dispatcher
in source form: it maps opcodes to library functions (`r_ble_ll_*`, `r_btdm_hci_*_handler`),
so the set of supported commands can be read there.

Seen on the board under Linux (stage 6a): one unsolicited event when the controller task
starts, `04 0e 03 01 00 00` (Command Complete for opcode 0, one command credit); Reset,
Read Local Version Information (`HCI version 0x0e, LMP version 0x0e, manufacturer 0x02e5`),
Read BD_ADDR, Set Event Mask, LE Set Event Mask, LE Set Scan Parameters and LE Set Scan Enable
all answer within 1.5 to 5 ms; advertising reports arrive one per event.

### 6.2 Mapping to the kernel's Bluetooth core

| Linux side | Controller side | Notes |
|---|---|---|
| `hci_alloc_dev()`, `hdev->bus = HCI_VIRTUAL` (or a new bus id), `hci_register_dev()` | | once, at driver init; `SET_HCIDEV_DEV` to the radio platform device |
| `hdev->open` | `s31b_init()` and `s31b_enable()` if not done | must run as a radio task (`s31k_run`): the payload is ILP32F code on its own stack |
| `hdev->close` | nothing yet | `esp_bt_controller_disable()` does not work under Linux (section 8); leave the controller enabled and send HCI Reset on the next open |
| `hdev->flush` | nothing | no queue of our own if send is synchronous |
| `hdev->send(hdev, skb)` | `skb_push(skb, 1)` with `hci_skb_pkt_type(skb)`, then `s31b_hci_send(skb->data, skb->len)`, `kfree_skb` | called in process context from the HCI work queues, but not as a radio task: hand the skb to a radio thread (a queue and one `s31k` task), or make `s31k_run` cheap enough per packet. Commands, ACL (`HCI_ACLDATA_PKT`), later ISO |
| `hci_recv_frame(hdev, skb)` | `s31k_bt_rx(pkt, len)` from the controller task | `bt_skb_alloc(len - 1, GFP_KERNEL)`, `hci_skb_pkt_type(skb) = pkt[0]`, `skb_put_data(skb, pkt + 1, len - 1)`. The call sleeps at most on allocation; the controller task is a kernel thread, so that is allowed |
| `hdev->setup` | optional | read the public address; nothing vendor-specific is needed to start |
| `hdev->set_bdaddr` | not available | the address comes from eFuse (base + 1) in `ble.c` |
| address, features | Read BD_ADDR, Read Local Supported Features, LE features | the controller is LE-only in this build: the kernel treats a controller whose features say "BR/EDR not supported" as LE-only without a quirk. Confirmed on the board in stage 6b |

Kernel configuration it needs: `CONFIG_BT`, `CONFIG_BT_LE`, and what they select
(`CRYPTO_AES`, `CRYPTO_CMAC`, `CRYPTO_ECB`, `CRYPTO_ECDH`, `CRYPTO_SHA256`); no `BT_BREDR`,
no UART or USB transport drivers. Size not measured. Userland for a first test: `btmon` and
`btmgmt` (BlueZ) or a 50-line program on a raw HCI socket; BlueZ's daemon needs D-Bus, which
the busybox image does not have.

Points that need care, from the source:

- Flow control is the host's duty (assertions above). The kernel's HCI core does respect
  command credits and LE buffer counts, so normal use should not hit them; a raw socket user
  can.
- The controller cannot do P-256 (section 3.2). The kernel's SMP uses its own ECDH, so LE
  Secure Connections should still work; the supported-commands bitmap has to be checked for
  what it advertises.
- `notify_host_recv` runs in the controller task. Whatever `hci_recv_frame` costs is taken
  from the link layer's task; the kernel only queues the skb there, which is short.
- After HCI Reset the event mask excludes LE Meta events until the host sets it (seen: a scan
  without Set Event Mask reported nothing while the MAC interrupt fired 150 times a second).
  A real host always sets it.

## 7. Coexistence with the Wi-Fi library already in the payload

All of this was exercised on the board in both orders (Bluetooth first, Wi-Fi first), see the
stage 6a record. What is shared and how the sources arrange it:

- **System start.** `esp_coex_adapter_register()` and `coex_pre_init()` must run once before
  either radio (`s31_system_init()` in the glue now, called by whichever comes first), and the
  ROM's CPU frequency must be set. Without the adapter `coex_init()` has nothing to call.
- **Coexistence library.** Both sides call `coex_init()` and `coex_enable()`; the library
  counts. The reference builds have `CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y` even without
  Bluetooth, so the Wi-Fi payload was already built for it. Bluetooth registers a scheme
  callback (`coex_schm_register_callback(COEX_SCHM_CALLBACK_TYPE_BT, ...)`) and a Wi-Fi channel
  change callback, and sets status bits as its state changes. Arbitration is by PTI in
  hardware (`SOC_COEX_HW_PTI`) plus the scheme tables in `libcoexist.a`.
- **PHY.** `esp_phy_enable(modem)` in `components/esp_phy/src/phy_init.c` keeps a flag per
  modem. The first user powers the PHY and calibrates (about 90 ms, no stored calibration
  data here); the second only sets its flag. `esp_phy_disable` powers down when the last flag
  goes. Seen: Bluetooth enable takes 100 ms alone and 18 ms when Wi-Fi had calibrated. The
  Bluetooth baseband is initialised separately by `esp_btbb_enable()`
  (`bt_bb_v2_init_cmplx`, reference-counted in `btbb_init.c`).
- **Modem clocks.** `modem_clock_module_enable(PERIPH_BT_MODULE)` and `PERIPH_BT_APB_MODULE`
  in `btdm_lp_enable_clock()`, with reference counts per clock in `modem_clock.c`; the low-power
  clock source for Bluetooth is selected with `modem_clock_select_lp_clock_source(PERIPH_BT_MODULE,
  RC_SLOW, 4)`, independent of the Wi-Fi selection.
- **Interrupts.** Disjoint sources (Wi-Fi 120 and 122, Bluetooth 124, 127, 133).
- **Heap.** One SRAM pool; together they peak at 72 KB of 128 KB.
- **CPU.** All radio threads and interrupts are on CPU 1 under Linux.

Measured together: a 10 s passive BLE scan gives 1392 to 1438 reports from 66 to 69
advertisers whether Wi-Fi is off, started, or was started first; `iw dev wlan0 scan` lists 13
to 16 BSS before, between and after Bluetooth scans. Not measured: both scanning at the same
instant, throughput on either side, anything while connected.

## 8. What is missing or wrong today

1. **Disable and deinit.** `r_btdm_task_disable` deletes the controller task from another
   thread and then deletes its queue. The kernel OS layer cannot delete another task
   (`s31k_task_delete`), so the task stays blocked on freed memory. A second enable then fails
   to get the MAC interrupt back because the interrupt shim allocates a new number for a source
   that is still requested (HCI commands answered, a scan reported nothing). The driver refuses
   `bt disable`. Needs: task deletion in the OS layer (a kill flag checked in the wait
   primitives, the deleter waiting for the exit), slot reuse in `esp_intr_alloc`.
2. **Static data outside the SRAM window** (section 4).
3. **Slow clock.** The controller is told 136000 / 5 Hz; ESP-IDF calibrates the RC oscillator.
   Only sleep timing uses it and `CONFIG_BT_CTRL_SLEEP_ENABLE` is off, but connection
   supervision across the modem's low-power timer was not looked at.
4. **Timing.** `PREEMPT_NONE`, `HZ=250`, no high-resolution timers: callouts are late by up
   to 4 ms, the controller task runs when the scheduler gets to it, the MAC interrupt handler
   runs from flash. Enough for HCI and passive scanning. Advertising, scanning with requests
   and above all connections have deadlines (the link layer must prepare each connection
   event in time); unknown until tried. ESP-IDF runs these interrupts at level 3 above almost
   everything; Linux has one level.
5. **Report rate.** 140 reports per second under Linux against 170 under ESP-IDF half an hour
   earlier, same scan parameters. Environment or lost receive windows: not determined.
6. **Stack of the controller task** is kernel memory, not SRAM. No problem seen.
7. **Calibration data** is not stored (as for Wi-Fi): full calibration on first use per boot.
8. **Classic Bluetooth**: `libbredr_app.a` needs `bredr.c`, `bredr_mempool.c`, more RAM and
   the 136 kHz clock is not accepted for it (`BT_CTRL_LP_CLK_SRC_DEFAULT` depends on a 32 kHz
   crystal or BLE-only). Out of scope until LE is solid.

## 9. Plan for stage 6

| Step | Content | Exit test | Main risk |
|---|---|---|---|
| 6a (done) | Controller in the payload, init and enable from `/proc/s31radio`, raw HCI, passive scan, Wi-Fi unaffected | `bt all`, `bt scan`, `iw scan` in one boot | done; see record |
| 6b (done) | Kernel `CONFIG_BT`, `hci_dev` as in 6.2, send through a radio thread | done with our own tool instead of BlueZ: `s31bt info`, `mgmt info`, `lescan`, `mgmt watch`; see `stage6b-hci-dev.md` | done: +356 KB of xipImage; no assertion seen. New: reception drops with memory traffic on the other CPU |
| 6c | OS layer: task deletion, interrupt slot reuse; `hdev->close` really disables | 20 open/close cycles, SRAM use returns to the same value | touching wait primitives that Wi-Fi uses |
| 6d | Static data in SRAM (section 4), or evidence that it is not needed | no difference in behaviour; a write watch on the aliased ranges stays silent | XIP linker script |
| 6e | First transmissions, when allowed: active scan, advertising, one connection to a test peer | scan responses seen, connection holds 10 minutes, no supervision timeout | timing under `PREEMPT_NONE` (item 4); may need `CONFIG_PREEMPT`, hrtimers, the task at real-time priority |
| 6f | Wi-Fi and Bluetooth under load together | Wi-Fi throughput with a BLE connection alive | coexistence schemes never exercised here |

Transmitting steps (6e, 6f) are outside what has been permitted so far: every run to date is
receive-only.
