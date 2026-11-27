# Wi-Fi on the ESP32-C3 and the web-server gate

Phase 3, task 64. The spec of the Wi-Fi half of the blob OS layer
(`std/hal/arch/riscv/esp_wifi/`: the binding `esp_wifi.mt`, the link logic
`link/link.mt`, the ISRs `isr/isr.mt`, the C half `c/wifi.c` with the
ESP-IDF headers it follows in `c/idf/`, the bindgen header
`include/esp_wifi_mote.h`), of the shared layer's additions
(`std/hal/arch/riscv/esp_osi/`: the Wi-Fi table's objects, the split of
its C half into `esp_osi.o` and `bt.o`), of the supplicant `std.wpa`
(`std/wpa/`), of the vendored Wi-Fi archives (`vendor/esp32c3/`), of the
gate's program (`test/hw/esp32c3/web/`), its suite twin
(`test/http/gate/`), its test client and scripts (`test/hw/esp32c3/
http_host.c`, `http.sh`, `test/hw/check_http.sh`), and of `test/wifi/`
(the four `mote size` lines the gate is measured by are docs/link.md §8
and §8.1's, and the `net` line docs/net.md §3's). The blob OS layer itself is docs/blob_osi.md; std.net is
docs/net.md; std.http is docs/http.md.

The plan (task 64): "Link the C3's libnet80211.a, libpp.a and
libcoexist.a through the task 60 OSI layer (the unresolved-symbol list
grows and shrinks again), bind esp_wifi_* through bindgen, and implement
NetDevice on the Wi-Fi driver's raw transmit and receive callbacks (the
driver hands up Ethernet frames; the task 62 stack sits on top, with no
lwIP anywhere in the image). wifi.join(ssid, psk) is one call in main."

```
use hal.arch.riscv.esp_wifi as wifi
use net

async fn main() {
    let dev = (await wifi.join(&SSID, &PSK)).unwrap()   // the one call
    net.init(wifi.mac())
    let _ = spawn net.run(dev)
    net.dhcp()
    let addr = await net.up()
    …
}
```

## 1. The pieces

```
  program        std.net (net.run, TcpListener, …)  ←→  std.http
     │                    │ NetDevice: send, recv
  hal.arch.riscv.esp_wifi: join(), Wifi { send, recv }, the callbacks
     │   link/: the receive ring, the station (std.wpa between the driver's
     │          association and its EAPOL frames), the driver's events
  hal.arch.riscv.esp_osi: threads on the executor, semaphores, queues,
     │   event groups, recursive mutexes, the blob heap (objects/)
  C halves: c/wifi.c (wifi_osi_funcs_t, coex_adapter_funcs_t, struct
     │   wpa_funcs, wpa_crypto_funcs_t, the API thread, interrupts,
     │   timers, the receive callback), esp_osi.c (threads, heap)
  Espressif's archives: libnet80211.a libpp.a libcore.a libcoexist.a
                        libphy.a, the mask ROM by its symbol files
```

No lwIP: the driver's receive callback hands Ethernet frames to the
binding's ring, std.net's task takes them; std.net's frames go to the
driver's `esp_wifi_internal_tx`. `test/wifi/expected/blob.txt` lists every
input of the link; none is ESP-IDF's netif or lwIP.

## 2. The blobs (docs/phase3.md §2.7)

`vendor/esp32c3/` gains, each with its source, commit, licence
(Apache-2.0, the same `LICENSE`) and SHA-256 in `vendor/esp32c3/README.md`
and fetched again and checked by `vendor/esp32c3/fetch.sh`:

| file | bytes | from |
|---|---|---|
| `libnet80211.a` | 1 148 912 | `espressif/esp32-wifi-lib` at ESP-IDF v5.4.1's submodule commit `3b8d9c4` |
| `libpp.a` | 523 058 | the same |
| `libcore.a` | 4 012 | the same: one member, `misc_nvs.o`, which `libnet80211.a` cannot link without |
| `libcoexist.a` | 83 930 | `espressif/esp-coex-lib` at `bd19cd5` |

`libphy.a` and the ROM's symbol files are task 60's. Not taken:
`libmesh.a` (the mesh functions `ieee80211_ioctl.o` names are refusals in
the C half, §3.5), `libespnow.a`, `libsmartconfig.a`, `libwapi.a`. A
project names the archives in `[c] archives`, so each is hashed into its
`mote.lock` (docs/esp.md §6).

The unresolved list (`sh test/wifi/run.sh ./mote .`, goldens in
`test/wifi/expected/`), with the entry points the layer calls wanted:

| link | undefined | what they are |
|---|---|---|
| the five archives alone | 132 | the mask ROM's functions and variables, libgcc's helpers |
| + the ROM's symbol files | 26 | the OS ESP-IDF would be: `WIFI_EVENT`, `free`, `puts`, `sprintf`, the printf hooks, `hexstr2bin`, 15 of the mesh, the PHY's critical section |
| + the C halves `libesp_wifi.a`, `libesp_osi.a` | 47 | the `mote_osi_*`, `mote_wifi_*` and `mote_wpa_*` callbacks the Mote side writes |
| + the gate's program | 0 | `test/hw/esp32c3/web/web.mt` (its `mote size` golden) |

The plan's fallback, ESP-IDF's own OSI linked as an archive, is not
taken: the Wi-Fi table is larger than the BLE controller's (about 130
entries against 58), but its entries map onto objects the executor
carries (§3.1); ESP-IDF's would bring FreeRTOS, newlib's heap and
`esp_timer` with it.

## 3. The C half: `c/wifi.c` (`libesp_wifi.a`)

Built once by `c/build.sh` (clang, rv32imc, ilp32, `llvm-ar D`) and
committed. Like `esp_osi.c` it holds no logic but pointers: each entry
turns the driver's pointers into numbers and calls a Mote callback by
name. What only C can hold: the handlers the driver gives (its interrupt
lines' and its timers', function pointers with an argument), the
configuration structs the driver reads, and the API thread's loop (§4).

The layouts are ESP-IDF v5.4.1's: `wifi_osi_funcs_t` is
`c/idf/wifi_os_adapter.h` itself, included (its version 8, magic
`0xDEADBEAF`); `struct wpa_funcs` is copied from `c/idf/esp_wifi_driver.h`;
`wifi_init_config_t` (152 bytes), `wpa_crypto_funcs_t` (44) and
`wifi_sta_config_t` (184) are declared in the file with
`_Static_assert`s of the offsets `mote cparse` gives for
`test/cparse/vendor`'s `esp_wifi.h` (`test/wifi/expected/layout.txt`). The
archives carry the MD5 prefixes of the headers they were built against
(ESP-IDF's `test_md5.sh`): those of `wifi_os_adapter.h` (`66dd6c8`),
`esp_wifi_driver.h` (`b795284`) and `esp_wifi_crypto_types.h` (`80e5949`)
are in `libnet80211.a` (`test/wifi/expected/md5.txt`), and the API thread
hands them to `esp_wifi_internal_*_md5_check` before anything else.

### 3.1 The OS table

| entries | what they do |
|---|---|
| semaphores, `_wifi_thread_semphr_get` | the layer's semaphores (`mote_osi_sem_*`); a thread's own semaphore made when it first asks (`mote_osi_thread_sem`, index 0 outside every thread) |
| mutexes, recursive or not | every mutex is taken recursively, as ESP-IDF's `xSemaphoreTakeRecursive`: a semaphore of max 1 with an owner (a thread id plus one) and a depth (`mote_osi_rmutex_take`, `_give`) |
| queues | the layer's (`esp_osi_queue_xfer`); to the front: the slot before the oldest item (`mote_osi_queue_front`, `queue_done(id, 2)`); `_queue_msg_waiting`; `wifi_create_queue` a `{handle, storage}` pair in the heap |
| event groups | 24 bits a group, `GROUPS` = 4 (`objects.mt`): set wakes every thread waiting on the group, each tests its wait again (all or any, cleared on exit or not); clear answers the bits before |
| tasks | the layer's threads (`esp_osi_task_create`); `_task_delay` blocks the thread on its timeout alone (`W_DELAY`); a tick is a millisecond: `_task_ms_to_tick` is the identity, and every wait the driver gives in ticks is milliseconds to the layer |
| memory | the blob heap: malloc, calloc, zalloc, realloc (the old block's size from the heap's table, `mote_osi_block_size`), `free` by name (`hal_crypto.o` calls it); `_get_free_heap_size` |
| critical sections | `mote_osi_mask`/`_unmask` (they nest) |
| time | `mote_osi_time_us`: the executor's microseconds made 64 bits by counting their wraps (the driver asks often enough to see each) |
| random | the C3's `RNG_DATA_REG` (TRM §25), random while the radio runs |
| events | `_event_post` under `WIFI_EVENT` (a string the C half defines, `ESP_EVENT_DEFINE_BASE`) to `mote_wifi_event(id, data)` |
| MAC address | the eFuse's, plus the type (station 0, SoftAP 1, BT 2), as `esp_read_mac` derives them |
| clocks, MAC reset, PHY | `mote_wifi_clock` (the C3's Wi-Fi clock bits are none, `SYSTEM_WIFI_CLK_WIFI_EN_M` = 0: the common ones, 0x78078F, and the bits they leave off, 0x31840, the BT module's among them: with the common ones alone libpp's `hal_init` waits forever for the MAC's acknowledgement on a SuperMini; with the power domain on and out of isolation), `mote_wifi_reset_mac` (`SYSTEM_WIFIMAC_RST`, bit 2), `mote_wifi_phy` (the first enable: the modem up and `register_chipv7_phy` with ESP-IDF's init data, every rate's target power at 8.5 dBm (§11), and a full calibration; then `phy_wifi_enable_set`) |
| coexistence | libcoexist.a's own entries, as ESP-IDF's adapter calls them with the software coexistence on; its adapter table `coex_adapter_funcs_t` (version 2) registered before `coex_pre_init` |
| NVS | `nvs_enable` is 0; every entry answers `ESP_ERR_NVS_NOT_FOUND`, as an empty NVS does |
| logs, power management, DPORT stalls, APB requests, RTC isolation | nothing (Mote's log table cannot decode printf formats; modem sleep is off, `esp_wifi_set_ps(WIFI_PS_NONE)`) |

### 3.2 Interrupts

The driver routes a source to a CPU line (`_set_intr`), gives the line's
handler (`_set_isr`) and enables lines by mask (`_ints_on`). The startup
routes the sources Mote has ISRs for to lines of its own (docs/rv32.md
§4.1), so the driver's line number is a key: `isr/isr.mt`'s `#[isr(WIFI_MAC)]`
and `#[isr(WIFI_PWR)]` (sources 0 and 2) call `esp_wifi_isr(source)`,
which runs the handler of the line the driver routed that source to,
while that line is enabled. Up to 4 lines (`WIFI_INTRS`).

### 3.3 Timers

An `ETSTimer` is the driver's struct; its address is the key of one of 16
slots (`WIFI_TIMERS`) holding the function and argument. Mote keeps the
deadlines (`mote_wifi_timer_arm(slot, us, repeat)`, `_disarm`) and its
task `timers()` calls `esp_wifi_timer_fire(slot)` when one is due:
outside every blob thread, as ESP-IDF's `esp_timer` task is outside the
Wi-Fi task.

### 3.4 The configuration

`WIFI_INIT_CONFIG_DEFAULT()` with ESP-IDF v5.4.1's Kconfig defaults (10
static and 32 dynamic receive buffers, 32 dynamic transmit buffers, AMPDU
both ways, a block-ack window of 6, 32 management short buffers) except:
`nvs_enable` 0, `feature_caps` 0 (no WPA3-SAE, FTM, GCMP, GMAC, 802.11r,
enterprise). The station's `wifi_config_t` is written by
`esp_wifi_set_sta(ssid, psk)`: the SSID (1 to 32 bytes), the passphrase
(8 to 63, or none for an open network), the threshold WPA2-PSK, a listen
interval of 3, management-frame protection off.

### 3.5 What the archives want of the rest of ESP-IDF

`net80211_printf`, `pp_printf`, `coexist_printf`, `puts`, `coex_pti_print`:
nothing. `hexstr2bin`: hostap's. The 13 mesh functions
`ieee80211_ioctl.o` and `ieee80211_proto.o` name: `ESP_ERR_NOT_SUPPORTED`
(0x106) or nothing; a station never makes the mesh's ioctls.
`phy_enter_critical`, `phy_exit_critical`, `phy_printf` and `sprintf` are
`esp_osi.o`'s, shared with the BLE controller.

### 3.6 The layer's C half, split

`libesp_osi.a` is three members now: `esp_osi.o` (the threads and their
switch's callers, the queue slot's copy, the heap's pointers, what
libphy.a wants of an OS, and the functions `wifi.c` shares:
`esp_osi_task_create`, `_task_delete`, `_yield`, `_in_isr`, `_malloc`,
`_free`, `_queue_xfer`), `bt.o` (the BLE controller's `struct
osi_funcs_t`, its interrupt slots, `esp_osi_register`) and `vhci.o`. A
Wi-Fi program links `esp_osi.o` without the BLE table, which would want
`btdm_osi_funcs_register` (docs/blob_osi.md §3).

## 4. The API thread

The driver's API (`esp_wifi_init_internal`, `_set_mode`, `_start`,
`_set_config`, `_connect_internal`) posts to the driver's own task and
waits for its answer on the calling thread's semaphore. A Mote task cannot
wait inside C, and outside a blob thread the layer's waits give up at once
(docs/blob_osi.md §4), so the C half has a thread of its own,
`esp_wifi_api_spawn()` (3 KB of stack from the heap, priority 5): it loops
on `mote_wifi_api_next()`, which blocks on a layer semaphore until Mote
names a call (`OP_INIT`, `OP_START`, `OP_CONFIG`, `OP_CONNECT`,
`OP_DISCONNECT` of `include/esp_wifi_mote.h`), makes it, and hands the
result to `mote_wifi_api_done(r)`, which signals the Mote task awaiting
`call(op)`. `OP_INIT` registers the coexistence adapter, calls
`coex_pre_init`, `esp_wifi_init_internal` with the configuration, registers
the supplicant's table, the EAPOL transmit-done callback and the station's
receive callback; `OP_START` sets station mode, power saving off, and
starts.

## 5. The supplicant: `std.wpa`

WPA2-PSK with CCMP as the pairwise and the group cipher (IEEE 802.11-2020
§12.7), as plain functions over bytes: no executor, no driver, no C.

### 5.1 The primitives

SHA-1 (FIPS 180-4 §6.1), HMAC-SHA1 (RFC 2104) keyed once with its two
pads' states kept (`hmac`, `hmac3` over a message in up to three parts),
PBKDF2-HMAC-SHA1 (RFC 8018 §5.2) with a fast path for its 20-byte
iterations (each one block per hash, padded in place), the PMK
(`pmk(passphrase, ssid)`: 4096 iterations, 256 bits; about 0.85 s at
160 MHz), the PRF (§12.7.1.2), AES key unwrap (RFC 3394 §2.2.2) over
std.crypto.aes128's software.

### 5.2 Elements

`RSN_IE`: the station's RSN element (version 1, CCMP group and pairwise,
PSK, no capabilities), in the association request and in message 2. The
binding hands the driver a copy in RAM two bytes in (`set_ie`): with flag 1
`esp_wifi_set_appie_internal` keeps the buffer as its record `{ u16
length; element }`, writing the length into its first two bytes, so a
constant in flash faults and an element at offset 0 loses its ID and
length (the request then goes without one: status 12).
`parse_ie(e)`: a beacon's RSN element or WPA vendor element (00-50-F2 type
1) into what ESP-IDF's `wifi_wpa_ie_t` holds: proto (hostap's WPA 1, RSN
2), the pairwise list as one `wifi_cipher_type_t` (TKIP and CCMP together
are `TKIP_CCMP`), the group cipher, the AKMs as hostap's `WPA_KEY_MGMT_*`
bits, the capabilities, the PMKIDs' count and offset, the management group
cipher; None when it is cut short or another element. The driver calls it
through the supplicant table for every AP it scans.

### 5.3 The handshakes

`Sm`: the PMK, the PTK (KCK, KEK, TK), both nonces, the replay counter,
the GTK with its key ID and receive counter, the frame to send.
`begin(sm, aa, snonce)` at association; `rx(sm, frame)` for each EAPOL
frame from the AP answers bits of `SEND` (the frame in `out`), `PAIRWISE`,
`GROUP`, `DONE`, `PENDING`, or 0 with the reason in `drop` (`D_FORMAT`,
`D_REPLAY`, `D_MIC`, `D_KEYDATA`, `D_ORDER`):

- message 1 (pairwise, ack): the ANonce, the PTK, message 2 (MIC, the
  SNonce, the RSN element as key data, key length 0);
- message 3 (install, ack, MIC, secure, encrypted, the same ANonce): its
  MIC, the key data unwrapped under the KEK, the GTK KDE (key ID, the
  GTK), the RSC; message 4 (MIC, secure) and `PENDING`: the keys are
  installed by `txdone(sm, true)` once message 4 is out, so that it goes
  in the clear (ESP-IDF does the same in its transmit-done callback);
- a group message 1 after the 4-way handshake: the new GTK, group
  message 2 at once and `GROUP`.

A replay counter not newer than the last is dropped, a frame whose MIC
is wrong too. Not checked: message 3's RSN element against the beacon's
(the station does not keep the beacon's; open, §11).

### 5.4 Tests

`mote test std/wpa` (rv32noa, 16 tests): SHA-1 (FIPS 180-4's three
examples), HMAC-SHA1 (RFC 2202 cases 1, 2, 6), PBKDF2 (RFC 6070 c = 1, 2,
4096), the PSK mapping (IEEE 802.11-2020 J.4.2's first vector, its first
block; the second block's index at 2 iterations, worked out with Python's
hashlib from RFC 8018's definition), the PRF (J.3.2's PRF-512 cases),
RFC 3394 §4.1's unwrap and a corrupted one; five element parses; the
4-way handshake against a mock AP that builds its frames from Figure
12-32, MICs them and wraps its key data with RFC 3394 §2.2.1 written in
the test, its PTK worked out with Python from §12.7.1.3 (the station must
derive the same TK), the drops, the group rekey.

## 6. The binding: `hal.arch.riscv.esp_wifi`

- `join(ssid, psk) -> Result<Wifi, Error>`: `start()` the first time (the
  ISRs bound, `osi.run()` and `timers()` spawned, the API thread, `OP_INIT`,
  `OP_START`, the station started within 5 s), the station's MAC, the PMK,
  the configuration (`esp_wifi_set_sta`, `OP_CONFIG`), `OP_CONNECT`; then
  it waits up to 30 s for the driver's `WIFI_EVENT_STA_CONNECTED` (after
  the handshake) or `_DISCONNECTED` (`Error.Failed(reason)`,
  `wifi_err_reason_t`). `Error`: `Heap`, `Init(r)`, `Network` (an SSID of
  1 to 32 bytes, a passphrase of 8 to 63 or none), `Connect(r)`,
  `Failed(reason)`, `Timeout`.
- `Wifi`, a `hal.traits.NetDevice`: `send` hands the frame to
  `esp_wifi_internal_tx`, which copies it; a frame the driver has no
  buffer for is tried again after a millisecond, three times, then lost
  (counted in `tx_fails`). `recv` takes the oldest frame of the receive
  ring, which `mote_wifi_rx` fills on the driver's thread (6144 bytes:
  four full frames; a frame without room is dropped and counted,
  `dropped()`); cancel-safe, a frame leaves the ring whole or not at all.
- `state()`, `mac()`, `reason()`, `dropped()`.
- The supplicant's entries: `mote_wpa_connect` (the driver chose its AP:
  the RSN element and the association, `link.connect`),
  `mote_wpa_rx_eapol`, `mote_wpa_txdone`, `mote_wpa_in_4way`,
  `mote_wpa_disconnected`, `mote_wpa_parse_ie`, and the crypto table's
  `mote_wpa_pbkdf2`. The crypto table's other entries (SHA-256, AES-CBC,
  OMAC1, software CCMP and GMAC) refuse: WPA2-PSK with CCMP in hardware
  does not ask for them; WPA3, PMF, WPS and GCMP would.

### 6.1 Bindgen

`use c.esp_wifi_mote` generates the module from `include/esp_wifi_mote.h`
(docs/bindgen.md §5) with the project's `[c] headers` (that directory and
`test/cparse/vendor`'s ESP-IDF subset): the C half's entry points, the
driver's `esp_wifi_get_macaddr_internal`, `wifi_interface_t`,
`wifi_event_t` and `wifi_err_reason_t` (named by a declaration nothing
defines, `mote_wifi_types`, since bindgen takes what the header's own
declarations name), and the constants of `esp_wifi_driver.h` the binding
uses.

### 6.2 A callback that calls the driver

A C function may call any `#[c_callback]` fn (docs/cabi.md §7), so a
callback that calls the driver (the supplicant's replies and keys, the
PHY's bring-up) is a cycle to `mote stack`. The driver's entry points a
callback calls are declared in `esp_wifi.mt`'s own `extern "C"` block
(their prototypes are in the header's comment) with
`#[recursive(max_depth = 2)]`, as are the callbacks, the `Esp` driver's
methods and link's functions that call the `Driver`: the driver does not
call back into the entry it came from, and the depth is one callback
inside another (a mutex, the heap). A bindgen module cannot carry the
attribute; the stack analysis takes a C call's bound from its extern
declaration (`max_depth_of` in `src/stack.c`, docs/cabi.md §7).

## 7. The link logic: `hal.arch.riscv.esp_wifi.link`

Written against a `Driver` trait (`tx`, `set_ie`, `connect`, `set_key`,
`auth_done`), so that the binding's `Esp` and a test's mock run the same
code: the receive ring (`Ring<n>`: frames behind a two-byte length,
`put`, `take`, `dropped`), and the `Station`: `connect(st, d, bssid,
snonce)` (the RSN element, the handshake begun, the association; an open
network sets no element), `eapol(st, d, src, frame)` (only from the AP;
std.wpa's answer acted on: the reply as an Ethernet frame to the AP from
the station, EtherType 0x888E; the pairwise key; the group key to the
broadcast address with its RSC; `auth_done`), `txdone`, `event` (start,
stop, connected, disconnected with the reason at byte 39 of
`wifi_event_sta_disconnected_t`).

`mote test std/hal/arch/riscv/esp_wifi` (rv32noa, 5 tests) runs it
against a mock driver that plays the AP (its frames built as std.wpa's
handshake test builds them): the WPA2 join from the element to the keys
and `auth_done`, no key before message 4 is out, frames from another
station refused, an open network, a disconnection's reason, the ring's
order, wrap and drops.

## 8. The gate's program and its numbers

`test/hw/esp32c3/web/web.mt`: doc.pdf's web server (docs/http.md §1) with
`wifi.join` in main, DHCP, `net.listen(80, 64)`, the page from flash
(`index.html`, 767 bytes, by `comptime io.read_bytes`), `/temp` the SHT40
(I2C0, SDA GPIO5, SCL GPIO6) as `{"seq": N, "c": X}`, keep-alive and
`with_timeout(10.s(), …)`. The SSID and passphrase are `wifi/ssid` and
`wifi/psk`, placeholders in the tree; `http.sh` writes the real ones into
a copy. Two lines differ from doc.pdf, each for a limit:

- `#[pool(dynamic, stack = conns)]` for doc.pdf's `#[pool(64)]`: a static
  pool's instances take a ready bit each, and the full executor has 32
  (docs/exec.md §14.9); a dynamic pool has one for all.
- `[u8; ..384]` for doc.pdf's `[u8; ..1024]`: the 64 instances come from
  one pinned data stack, and every data stack together is at most 64 KB
  (docs/stacks.md): 984 bytes an instance. A request head longer than
  about 380 bytes is answered 431 (a browser's usually fits; the test
  client's is 40).

`mote size web.mt` prints the four on lines of their own, its golden
`web.expected`: the `net` line after the bar, the blob's `linked C
objects` line and its `blob heap` line after the object table, and
`mote code` last (docs/link.md §8.1, task 61's line, which also splits
the Mote code into the program's and the binding's):

```
net      ram 79137 bytes: 4897 + 64 connections x 1160; task net.run<Wifi> 64 bytes, its device's included
linked C objects: 82, 378126 bytes of flash, 7356 of data, 10209 of bss
blob heap ([c] blob_heap): 98304 bytes of bss at 0x3fca98c0, for the C objects alone
mote code 68610 bytes of flash beside the C objects' 385482: 56244 of the program, 12366 of the modules that bind them (…)
```

(Until the merge with task 61 this task printed lines of its own,
`mote` and `blob`, before and after the `net` line; task 61's
`mote code` line is the same figure, the bar's flash less the C
objects', so its lines are kept and this task's dropped.)

The plan's line, 12 KB of Mote code, is **not met**: 68 610 bytes
(80 130 when this task was merged; 78 594 after the blob OS layer's
rewrite for the beacon, docs/beacon.md §3). The compiler work that took it
there is general, and every program it touches shrinks or stays
(`bench/sizes.md`): the inlining rules of docs/passes.md §9 and §9.1 (a
large plain function's calls keep the plain budget inside a task; a
callee called once stays a call when it and its caller are both large,
so `exec.full.run` is 7.8 KB, not 39 KB, with a frame of 192 bytes, not
1664), and on the Cortex-M and RISC-V parts the merge of a function's
instances for flash and RAM arguments (docs/passes.md §3), together
9 984 bytes of the merged tree's 78 594. `bench/gates.txt`'s `http` line
is the size, which only tightens; `http.sh --dry-run` and
`bench/size.sh` enforce it.

Where the 68 610 bytes are, by source file (the ELF's line table: each
instruction for the file of the IR instruction it came from, wherever
the middle end copied it; flash constants, the startup's tables, trap
stubs and alignment are the 7.8 KB the table leaves out):

| | bytes |
|---|---:|
| std.net (`std/net/`: TCP 7.1 KB, DHCP 3.1 KB, ARP, UDP, IP, sockets, the buffers' accessors) | 21 576 |
| std.wpa (the WPA2-PSK supplicant: SHA-1, HMAC, PBKDF2, the PRF, the 4-way and group handshakes, key unwrap) | 10 094 |
| std.http (the request reader, the response writers) | 6 278 |
| the blob OS layer (`hal.arch.riscv.esp_osi`, with its objects) | 6 224 |
| the Wi-Fi binding (`hal.arch.riscv.esp_wifi`, its link logic and ISRs) | 6 014 |
| the executor (`exec.full`, `exec.event`) | 3 112 |
| web.mt (serve, server, sensor, main) | 1 992 |
| the SHT40 and hal.i2c | 1 548 |
| fmt (the log and `respond_fmt`'s formatter) | 1 376 |
| std.crypto.aes128 in software (std.wpa's key unwrap runs from a C callback, where the engine's async calls cannot) | 1 340 |
| the rest of the HAL, the startup, the runtime | 1 250 |

12 KB cannot be met by the compiler and library as they are: std.net
alone is 21.6 KB and std.wpa 10 KB. What would close the gap, in the
order of its size:

- **The RV32 backend's code density.** The image has 3 191 `c.mv` (6.4
  KB of register moves the allocator leaves), every static's address made
  again with `lui` at each use (only within a block is `t2` reused, so a
  run of small blocks repeats it), `sb`/`sh` with a full 12-bit offset
  where a held base would allow the compressed forms, and a growing
  array's `push` of a constant byte at about 22 bytes (DHCP's options,
  TCP's header). std.net's code in its echo example on the RP2350's
  Cortex-M33 is 19.3 KB (docs/net.md §11); a backend that held addresses
  and coalesced its moves would take a large share off every module.
- **Checks.** About 590 bounds and overflow checks remain (`mote size
  --checks`), each a compare and a 4-byte `jal` to its trap stub: ~5 KB.
  The check elimination learns only from a plain `if` (not from `&&`,
  `||`, an if-expression, a value a call returns or a loaded field).
- **The libraries.** A WPA2-PSK supplicant in the blob (ESP-IDF's own,
  which the plan's figure may have assumed: libnet80211.a does not hold
  it) would take 10 KB of Mote with it; std.net builds its frames a byte
  at a time where a template copied and patched would be shorter.

The RAM is 268 KB of the C3's 393 KB: the stack 79 KB, serve's instances
63 KB, the heap 96 KB.

## 9. The check script and the suite's path

`test/hw/esp32c3/http.sh` (the board) makes `web/` a project in its
temporary directory with the network's name and passphrase
(`MOTE_WIFI_SSID`, `MOTE_WIFI_PSK`; `-S aht20` puts the AHT20's driver in
place of the SHT40's and `-i SDA,SCL` its pins, as `beacon.sh -S` does,
docs/beacon.md §6), runs
`mote flash --monitor` on the C3's USB-Serial-JTAG port until the server
logs `up A.B.C.D`, then `http_host run A.B.C.D index.html -n 64 -T 600`
into `test/hw/esp32c3/http.log` behind two `#` lines, and
`test/hw/check_http.sh` checks it.

`http_host.c` (C11 and POSIX, built by the script with the warnings of
`echo_host.c`): `run` opens N connections, each fetching `/temp` and `/`
in turn on its one connection a request a second (`-p`), spread over the
second, every response checked (status 200, no `Connection: close`, the
page byte for byte, the JSON's shape and a reading from -40 to 125 °C),
for `-T` seconds; then silence, and each connection is timed from its last
response to the server's close. `serve` is a stand-in for the board on
127.0.0.1 (the same page, the JSON, keep-alive, ten seconds).

The log's lines (`TIME info  conn K opened`, `… req R GET / 200 BYTES
ok`, `… req R GET /temp 200 BYTES ok seq N c100 C`, `… closed by the
server after MS ms idle`, `… FAIL …`) are the same in the board's log and
in the simulator's: `check_http.sh [-n CONNS] [-m SECONDS] [-w LO..HI]
[-b BYTES] LOG` requires no FAIL, each connection opened once (keep-alive),
its requests numbered without a gap, both paths, the page's bytes, the
readings in range with their sequence never going back, the span (590 s by
default), and one close by the server within 9.5 to 11.5 s.

`http.sh --dry-run`, in the suite as `wifi:http`:

1. the serve lines of `web.mt` and `test/http/gate/net.mt` (between the
   `// ---- serve` markers) are the same, and so are their pages;
2. `test/http/gate/net.mt`, the same server alone with the board's
   `[memory] net` (64 connections of 536 B), runs on the C3's simulator on
   the simulator's network device (task 62b, docs/sim_net.md §8) in place
   of the radio: its address by DHCP from `test/net/netclient.c -H`, the
   other station, which then opens 64 connections over the device with
   its own TCP and makes `http_host`'s requests and checks (two rounds of
   both paths half a second apart, then the silence), its lines http.log's
   (docs/sim_net.md §7); the SHT40 the script's mock at 25 °C; `client
   ok`, no fault, `stop until`, and `check_http.sh -m 1` on the lines: 256
   responses, 64 closes after 9.997 to 10.000 s. About 6 s of wall time
   (the loopback run it replaces, server and clients in one image, took
   13 s and 7 minutes under the sanitizers);
3. `http_host run` against `http_host serve`, 64 connections for 5 s,
   checked: the client's own path;
4. the board run's steps printed.

## 10. Tests

- `sh test/wifi/run.sh ./mote .` (`wifi` in `test/run.sh`): the
  unresolved lists (§2), the blob's regions and inputs, the MD5s (§3), the
  layouts (§3).
- `sh test/hw/esp32c3/http.sh --dry-run` (`wifi:http`), §9.
- `mote test std/wpa`, `mote test std/hal/arch/riscv/esp_wifi` (in `mote
  test std`).
- Golden cases: `test/hw/esp32c3/web/web.mt` (`mote size`: the four lines,
  the link with nothing undefined), `web.run.sim` (the program on the C3's
  simulator up to the radio, its main stack within `mote stack`'s bound
  and the blob threads' stacks in the heap apart, docs/sim_cm.md §9.5), `test/http/gate/net.mt` (`mote size
  --tasks`: 64 instances of serve in the pinned stack).
- What this task fixed on the way, each with what catches it:
  `pass_mono` roots the callbacks C calls once only an instance's extern
  call links them (`c_entries` in `src/opt.c`, docs/passes.md §4; the
  gate's `join` is an instance over flash slices): `web.mt`;
  a C call's stub takes `#[recursive]` from its extern declaration
  (`src/stack.c`): `web.mt`; std.net's `TcpStream.write` writes all of the
  data, std.stream's contract that std.http relies on (until now a
  response longer than the send ring was cut): `test/http/gate/`;
  a reference given for a raw pointer through an `if`'s arms was lowered
  as a load of what it names, so `join` handed the C half a byte for the
  passphrase's address (the debug build's verifier refuses it):
  `test/ir/raw_ptr_if.mt`; the simulator kept the blob threads' sp out of
  the main stack's watermark and stops at the radio (`espradio`), with
  the C3's eFuse a blank register file: `web.run.sim`;
  std.net's table takes up to 128 connections (`NET_MAX_CONNECTIONS`):
  `test/net/cfg_keys`; the C3 simulator's console keeps 65 536 bytes
  (`J_LOG`): the gate's log; `mote link` takes 160 options
  (`OPTS_MAX_LINK`): `test/wifi/run.sh`'s map.

## 11. What is open

- **The board run** (2026-11-27, a SuperMini, rev v0.4, an AHT20 in place
  of the SHT40, `http.sh -S aht20 -i GPIO6,GPIO7`, a home router's hidden
  2.4 GHz WPA2-PSK network on channel 6): the driver comes up, joins (the
  4-way handshake in std.wpa, DHCP in std.net) and serves; `http.log` is
  that run. What it took, none of it visible in the simulator: the clock
  bits beyond the common ones (§3), the RSN element's buffer (§5.2), the
  transmit power capped at 8.5 dBm (at ESP-IDF's 20 dBm this board found
  no access point), and room in `[memory] stacks` for 64 instances of
  `serve`, which had grown to 1008 bytes (`http.sh` checks it now).
- **An iPhone's hotspot** (iOS, WPA2, 2.4 GHz) takes the association
  (status 0) and keeps beaconing, but never sends message 1 of the 4-way
  handshake, and the driver gives up after its 10 s (reason 204). The
  same build joins the router above; why the phone holds back is not
  known (a capture on the air would tell).
- **Debugging on the board.** The driver's own log (`wifi_log`, through
  the OS table's `_log_write`) is off: `log_write` drops it, since Mote's
  log table cannot decode printf formats, and `g_log_level` is 0. A
  debug build of `c/wifi.c` that formats it into the USB-Serial-JTAG FIFO,
  with `g_log_level` 5, shows each state change, the scan and the
  disconnection's reason; it is not in the tree.
- **The simulator's init.** With task 60b's mask ROM loaded, the gate's
  program runs on the C3's machine (`web.run.sim`) until libpp.a first
  touches the Wi-Fi MAC's registers, which the simulator does not model
  (`espradio`, docs/sim_esp.md §16): the layer's threads, the API thread,
  `esp_wifi_init_internal` up to the MAC. No frame goes over the air in
  the simulator; the suite's server run is on the simulator's network
  device (§9).
- **12 KB of Mote code** (§8): 68 610.
- **The supplicant** checks no message 3 RSN element against the beacon's
  (a downgrade an active attacker could try), offers CCMP only (no TKIP
  group cipher, no WPA3, no PMF), and keeps no PMK cache across joins.
- **The layer's table limits** are the BLE controller's: 96 heap blocks,
  24 semaphores, 8 queues, 4 threads, 4 event groups. Whether the Wi-Fi
  driver's init and its traffic fit them is measured on the board
  (`osi.heap_fails()`, a semaphore or queue the driver is refused);
  raising the heap table to 256 blocks and the semaphores to 32 costs
  every blob image 256 bytes of code, the BLE beacon's line in
  `bench/gates.txt` among them, so it waits for that measurement.
- `join` connects once; reconnecting after a disconnection is the
  program's (call `join` again).
