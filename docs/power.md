# Sleep that resets — the specification of `src/power.c`, of `hal.power` on the ESP parts, and of the kept statics

Phase 3, task 59 (its sleep side). doc.pdf, "Cores in the manifest, and
sleep that resets": "Power modes carry a reset_on_wake flag where the
hardware forgets the main core's RAM; such a power.sleep has type never,
power.wake_cause() answers at the next boot, and only statics placed in
lp_ram (or another retained region) survive it." And under the LP-core
beacon: "gyr check warns when a static is written before a
reset_on_wake sleep and not placed in a kept region."

| piece | where | what |
|---|---|---|
| the type `never` of a sleep that resets | `power_call_resets` in `src/power.c`, called by `src/check.c` at every call; `src/ir_lower.c` | §2 |
| `hal.power` on the ESP parts | `std/hal/power/power.esp.gyr`, the manifests' hooks (`deep_sleep`, `wake_source`, `rtc_alarm`, `rtc_alarm_every`, `core_wake`) | §2, §2.1, §3 |
| the console across a sleep | `connected`, `wait_host`, `wait_sent` in `std/hal/usbjtag/usbjtag.esp.gyr` | §2.1 |
| the startup's test of a wake, the kept statics' copy | `WAKE_RESET` (docs/manifest.md §26), `src/rv32_rt.c`'s startup | §3 |
| `in R` of a static, the kept statics' addresses | `power_static_region`, `power_place` in `src/power.c`; `thumb_layout_statics` in `src/thumb.c`; `src/rv32_out.c` | §4 |
| the warning | `power_check` in `src/power.c`, after `cores_after` in the front end | §5 |
| the simulator's deep sleep | docs/sim_esp.md §15 | §7 |

## 1. Words

A **reset-on-wake mode** is a sleep mode whose row of the manifest's
POWER says `reset_on_wake: true` (docs/manifest.md §26): the ESP32-C3's
and the ESP32-C6's `DeepSleep`. A **kept region** is a region of MEMORY
such a mode keeps (`mf_region.kept`): the C3's `rtc_sram` (8 KB of RTC
fast memory at 0x50000000), the C6's `lp_sram` (16 KB at 0x50000000). A
**kept static** is a static whose region is a kept one, other than the
statics' own (the region holding DEVICE.sram). A **wake** is a boot that
ends a sleep in a reset-on-wake mode; every other boot (power-on, a
software reset, a trap's, a watchdog's) is a **cold boot**.

## 2. A sleep that resets is typed `never`

A call of a function with `#[wake(mode, wake_on)]` (hal.power's `sleep`,
docs/manifest.md §10) whose `mode` argument is a constant variant of the
manifest's `enum Mode` (`Mode.DeepSleep`) has the type `never` when
POWER's row of that mode says `reset_on_wake: true`, though the function
returns nothing: the part does not come back from it, it boots again. So

    async fn main() -> never {
        …
        power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])   // never: main needs no loop after it
    }

checks, and code after such a call is unreachable (the lowering ends the
block with an unreachable trap, as after any call of a `never` function).
A mode computed at run time, or one POWER does not list or that goes on
after the sleep (`LightSleep`, `Idle`), gives the function's own type.
The checker reads POWER from its literal in the device module (each
row's `mode` string and `reset_on_wake` boolean), because the manifest's
constants are evaluated after type checking; the manifest pass reads the
same constant again (docs/manifest.md §26). Tests: `test/power/ok_never.gyr`,
`test/power/err_never.gyr` (the same with `Mode.LightSleep`: `expected
u32, found ()`).

`hal.power` on the ESP family (`std/hal/power/power.esp.gyr`):

| function | what |
|---|---|
| `sleep(mode, wake_on)` | `Mode.DeepSleep`: the manifest's `deep_sleep(wake_on) -> never`; else the core's wfi (Idle; LightSleep too, for now: the clocks are not stopped, §6) |
| `wake_after(d: Duration)` | the timer that wakes the part from a sleep that resets, `d` from now: the manifest's `rtc_alarm(d)` (the C3's RTC main timer, the C6's LP timer target 0), which counts the slow clock (RC_SLOW, 136 kHz nominal) through the sleep |
| `wake_every(period: Duration)` | the same timer one `period` after the alarm that ended the last sleep (the manifest's `rtc_alarm_every`: the alarm registers are the RTC's, the C6's LP timer's, which the sleep's reset leaves alone), so the wakes keep a fixed period however long each boot stays awake; one period from now when that alarm is not ahead (on the C3 by a thousandth of a period, on the C6 by a millisecond: a cold boot, a missed period) |
| `wake_cause() -> Option<Wake>` | the manifest's `wake_source()`: after a wake, the wake source that ended the sleep as `wake_on` names it (the C3's `RTC_CORE` or `GPIO`; the C6's `core.lp` or `LP_RTC_TIMER`), None after a cold boot. doc.pdf: "power.wake_cause() answers at the next boot" |
| `wake(target: Wake)` | the manifest's `core_wake(target)`: on the C6's LP core, `power.wake(core.hp)` is the PMU's `lp_trigger_hp` (docs/cores.md §11); the C3's does nothing |
| `reset() -> never` | hal.cpu.restart (the manifest's RESET) |

The ESP family's `wake_cause()` gives the wake source, where the AVR and
Arm files give a `Cause` (a trap, the reset pin, …): on an ESP part the
question a program asks at boot is what woke it.

The C6's `deep_sleep` (ESP-IDF's `pmu_sleep_start`): PMU_SLP_WAKEUP_CNTL2
the wake enables (the LP timer bit 4, the LP core's request bit 11, as
recalled from ESP-IDF's `pmu_reg.h`; unchecked against the TRM), CNTL1
0, CNTL0's `sleep_req`; LP_CLKRST_RESET_CAUSE's `reset_cause` is 5 on a
wake, PMU_SLP_WAKEUP_STATUS0 says why. It has not run on a board.

### 2.1 The C3's deep sleep, as ESP-IDF enters it

Task 59 wrote the C3's `deep_sleep` from memory: DIG_PWC's `dg_wrap_pd_en`,
the wake enables, no rejection, `sleep_en`, a loop. On a SuperMini
(2026-11-18) the part slept and never came back: the RTC timer's wake
did not reset it, and with a host connected it never left the program at
all. The cause is in Espressif's SVD (the source of regs.gyr): DIG_PWC
resets to 0x00555010, with `dg_wrap_force_pu` (bit 20) and
`cpu_top_force_pu` (22) set, and DIG_ISO to 0xAA805080 with the domains'
`force_noiso` bits set. Only ESP-IDF's application startup clears them
(`esp_rtc_init` → `rtc_init`, `pwrctl_init`, in `port/esp32c3/rtc_init.c`;
the second-stage bootloader does not: `bootloader_esp32c3.c`,
`bootloader_clock_init.c` and `rtc_clk_init.c` leave DIG_PWC and DIG_ISO
alone). With `dg_wrap_force_pu` set, `sleep_en` keeps the digital domain
powered: a light sleep, after which the core goes on from the store,
into the loop, and never resets. The simulator had modelled a deep sleep
on `dg_wrap_pd_en` alone; it now models this (docs/sim_esp.md §15.1).

The manifest's `deep_sleep` is now ESP-IDF v5.4.1's `esp_deep_sleep_start`
on the C3, with the flags it gives a deep sleep (PD_DIG, PD_VDDSDIO,
PD_INT_8M, PD_XTAL, PD_WIFI, PD_BT, and NO_ULTRA_LOW, since nothing asks
for the ultra-low mode), each register write marked in the source with
its origin (`sleep_modes.c`, `rtc_sleep.c`, `rtc_init.c`, `rtc_clk.c`,
`hal/esp32c3/include/hal/rtc_cntl_ll.h`, `rtc_cntl_reg.h`, `soc/rtc.h`):

1. `rtc_clk_cpu_freq_set_xtal`: the CPU on the crystal (SYSCLK_CONF's
   divider to 1, then the source), the PLL powered down (OPTIONS0's
   `bb_i2c_force_pd`, `bbpll_i2c_force_pd`, `bbpll_force_pd`).
2. `rtc_init`'s power control: DIG_PWC's `force_pu` of the digital wrap,
   Wi-Fi, BT, CPU and peripheral domains cleared, DIG_ISO's `force_noiso`
   of the same and the pads' `force_unhold` and `force_noiso` cleared.
3. `rtc_sleep_init` with `rtc_sleep_get_default_config`'s deep-sleep
   values: `wifi_pd_en`, `bt_pd_en`, `dg_wrap_pd_en` set, `cpu_top_pd_en`
   and `dg_peri_pd_en` clear; the bias monitors 0, `bias_sleep_deep_slp`
   and `pd_cur_deep_slp` 1; ANA_CONF's I2C power-ups off; OPTIONS0's
   `bb_i2c_force_pu` and `xtl_force_pu` off; `lslp_mem_force_pu` and
   `fastmem_force_lpu` on; the RTC regulator forced up; RC_FAST's forces
   and the crystal's global no-gating off; VDD_SDIO under the state
   machine (`sdio_force` 0, `sdio_reg_pd_en` 1).
4. `rtc_sleep_low_init(…, true)`: TIMER1's waits at their defaults (20,
   100, 20).
5. `rtc_deep_sleep_start`: WAKEUP_STATE's `wakeup_ena` from `wake_on`
   (RTC_TIMER_TRIG_EN bit 3, RTC_GPIO_TRIG_EN bit 2), SLP_REJECT_CONF
   written 0 (the whole register: `esp_deep_sleep_start` allows no
   rejection), INT_CLR's `slp_reject` and `slp_wakeup`, STATE0's
   `sleep_en`, then the wait for INT_RAW's reject or wake bit. A deep
   sleep never gets past it; should it return (a rejection, or a domain
   still held up), a software reset (OPTIONS0's `sw_sys_rst`,
   `rtc_cntl_ll_reset_system`) follows, so the program starts again as
   a cold boot instead of hanging.

What differs from ESP-IDF, on purpose: the wake stub's RTC-memory CRC is
not computed (Gyr has no wake stub; RTC_CNTL_STORE6 stays 0, so the ROM
boots normally); the RTC regulator's sleep voltages, which ESP-IDF writes
over the analog I2C bus through a ROM function (I2C_DIG_REG's
EXT_RTC_DREG_SLEEP 25 with `dbg_atten_deep_slp` 15), are left at reset,
and `dbg_atten_deep_slp` with them at 0, "no drop", the choice ESP-IDF
itself makes for its RC_FAST and pre-ECO3 cases: a higher sleep current
than ESP-IDF's, never a lower RTC voltage.

**The slow clock, calibrated.** With §2.1's sleep entry a board woke and
counted (2026-11-18), but its `wake_every(3 s)` came every 2.743 s on
average: RC_SLOW ran about 149 kHz against the nominal 136 kHz
(`clk_tree_defs.h`'s SOC_CLK_RC_SLOW_FREQ_APPROX; `rtc_time.c` itself
calls it "the 150k RTC clock"). ESP-IDF calibrates it against the
crystal before every sleep (`sleep_low_power_clock_calibration` →
`rtc_clk_cal(RTC_CAL_RTC_MUX, CONFIG_RTC_CLK_CAL_CYCLES)`); the C3's
`rtc_alarm` and `rtc_alarm_every` now do the same each time they set an
alarm (`rtc_slow_period`, `rtc_clk_cal_internal` in
`port/esp32c3/rtc_time.c`, the registers of `timer_group_reg.h`): a
cycling calibration still running (RTCCALICFG's `start_cycling`, set at
reset) is ended by a timeout threshold of 1; then `clk_sel` 0 (RTC_MUX:
the slow clock), `start_cycling` 0, `max` 1024, RTCCALICFG2's
`timeout_thres` 1024 << 10 (RTC_SLOW_CLK_150K_CAL_TIMEOUT_THRES), `start`
0 then 1, a wait for `rdy` or `timeout`, RTCCALICFG1's `value` (the
crystal's cycles), `start` 0. The period is rtc_clk_cal's, in
microseconds with 19 fractional bits (RTC_CLK_CAL_FRACT), from the 40
MHz crystal: (cycles << 19 + 40·1024/2 − 1) / (40·1024); a duration is
`rtc_time_us_to_slowclk`'s (µs << 19) / period. A calibration that
times out falls back to the nominal 136 kHz. It takes 1024 slow cycles,
about 7 ms, each time.

`rtc_alarm` is `rtc_cntl_ll_set_wakeup_timer`: SLP_TIMER0 and SLP_TIMER1,
MAIN_TIMER_INT_CLR (bit 10 of INT_CLR), then `main_timer_alarm_en`; the
count it starts from is `rtc_cntl_ll_get_rtc_time`'s (TIME_UPDATE, then
TIME_LOW0 and TIME_HIGH0). `wake_source`: RTC_CNTL_RESET_STATE's
`reset_cause_procpu` is 5 (DEEPSLEEP_RESET, `reset_reasons.h`) on a wake,
SLP_WAKEUP_CAUSE's bits say which.

**The console across the sleep.** The USB-Serial-JTAG is in the digital
domain: while the part sleeps it is off the bus, and after the wake the
host must find it again (a 100 ms debounce and a 10 ms reset at least,
USB 2.0 §7.1.7.3 and §7.1.7.5, then enumeration, its driver, and a
monitor reopening the port, docs/flash.md §11.3). A record written
before then is lost. hal.usbjtag has what a program needs:
`connected()` (a start-of-frame since the last look: INT_RAW's
`sof_int_raw`, as ESP-IDF's `usb_serial_jtag_connection_monitor.c`
counts a host), `wait_host(max, settle)` (up to `max` for the first SOF,
then `settle` for the port to open; there is no register that says a
terminal has the port open: the C3's USB-Serial-JTAG has no DTR
register) and `wait_sent(tx, max)` (a flush, then the FIFO free again:
ESP-IDF's `usb_serial_jtag_wait_tx_done`, so the record is the host's
before the sleep powers the port down).

## 3. The startup: a wake or a cold boot

The manifest's `WAKE_RESET: WakeReset { reg, mask, value }` says how the
startup tells a wake: the boot is a wake when the word at `reg`, masked
with `mask`, is `value` (the C3: RTC_CNTL_RESET_STATE 0x60008038, mask
0x3F, value 5; the C6: LP_CLKRST_RESET_CAUSE 0x600B0410, mask 0x1F, value
5). The RV32 backend's startup (docs/rv32.md §3), after `.data` and
`.bss`, copies the kept statics' initial bytes from flash to their
addresses at a cold boot and leaves them as they are at a wake:

    lui/addi t0, WAKE_RESET.reg ; lw t0, 0(t0) ; li t1, mask ; and t0, t0, t1
    li t1, value ; beq t0, t1, 1f
    la t0, kept image ; li t1, kept start ; addi t2, t1, kept size ; copy loop
    1:

A part without WAKE_RESET copies them at every boot (no static then
survives a sleep, which the warning of §5 still says). This is what
ESP-IDF's second-stage bootloader does for `RTC_DATA_ATTR` (it skips the
RTC segments on a deep-sleep wake); Gyr's startup does it itself, so the
HEX image and the application image behave alike.

## 4. Where a static lives: `in R`, kept statics

`static NAME: T in R = …` names a memory space (`flash`, `ram`,
`eeprom`, `mapped`), and since task 59 may name a region of the
manifest's MEMORY instead: the statics' own (the region holding
DEVICE.sram, the default), or a kept region (§1):

    static var WAKES: u32 in rtc_sram = 0

A static in a region is in RAM for the type checker (a `&` to it is a
`&ram` reference). `power_check` (after the manifest pass) checks each
`in R` of a static that is not shared (a shared static's `in` is
cores_check's, docs/cores.md §3):

| error (at R) | when |
|---|---|
| `'X' is in R, which is no region of the P's MEMORY (a static's `in` names flash, ram, eeprom, mapped or a region)` | |
| `unknown memory space 'R'; expected flash, ram, eeprom or mapped` | the part has no MEMORY (or there is no part) |
| `'X' is in R; a static lives in the region of the P's statics (S) or in one a reset-on-wake sleep keeps (K; docs/power.md §4)` | a region that is neither (flash, the C3's `iram`) |

A shared static without `in` on a part whose statics' own region is not
in SHARED (the C6: `hp_sram`) lives in the first region SHARED names
(`lp_sram`): doc.pdf's "named with in lp_ram or chosen by the compiler
from the manifest" (docs/cores.md §3).

**The kept statics' addresses** (`power_place`, run by the driver before
the backend): each static of core 0's program whose region (1 + its index,
`ir_static.region`) is not the statics' own gets a fixed address
(`ir_static.addr`) in its region, from the region's top down, in the
order of the program's statics, each at its type's alignment (at least
4). A loaded core's program (docs/cores.md §11) gets the same address for
the same static, marked `ext`: core 0's image initialises it, the loaded
core's never does. `gyr ir` prints a static's region after its space
(`static var @WAKES: u32 in ram (rtc_sram) = 0`). The RV32 backend lays
the kept statics this image initialises out as one block (`kept_start`,
`kept_size`), its initial bytes in flash after the `.ramtext` image
(`kept_load`, symbol TS_KEPTLOAD), and the startup copies it (§3). The
Thumb and AVR backends refuse a kept static (`static X is placed in a
region a reset-on-wake sleep keeps, which the B backend does not
initialise`); no Arm or AVR manifest has a kept region.

## 5. The warning: a static the sleep forgets

`power_check` looks for the first call of a reset-on-wake sleep (§2) in
the program's own modules (not the standard library). When there is one,
each `static var` of the program's own modules that is written anywhere
in a function of those modules (an assignment to it, to a field or an
element of it, or a `&mut` borrow of it) and that is not a kept static
is warned about once, at its first write:

    warning: 'BOOTS' is written here, and power.sleep(Mode.DeepSleep, …) resets
    the esp32c3 on waking, which keeps only rtc_sram: at the next boot 'BOOTS'
    starts again from its initial value; to keep it, declare it in rtc_sram
    (docs/power.md §5)
    note: the sleep that resets is here

A loaded core's block runs on through the sleep (docs/cores.md §11):
writes in it are not warned about. The warning is a `warning_at` (it
does not fail the check). It does not follow the order of the writes and
the sleep: a static written after boot and read only before the sleep is
warned about too, because its value is gone at the next boot all the
same. Tests: `test/power/warn_static.gyr` (golden), `test/power/kept.gyr`
(no warning when the static is in rtc_sram).

## 6. What stays out

- **LightSleep** on the ESP parts is the core's wfi: the RTC's light-sleep
  sequence (clocks stopped, the digital domain kept) is not written yet,
  and the simulator has no light sleep (docs/sim_esp.md §15).
- **GPIO wake from deep sleep** is in the C3's wake enables, and the
  simulator does not model the RTC GPIO's wake (only the RTC timer and,
  on the C6, the LP core's request and the LP timer wake it).
- **The C6's slow clock** is still taken at its nominal 136 kHz: the
  calibration of §2.1 is the C3's (the C6's LP timer has its own; no
  board has run it).
- **The board runs**: the wake counter on a C3 SuperMini
  (`test/hw/esp32c3/wake.sh`, its log checked by `test/hw/check_wake.sh`)
  ran with §2.1's sleep entry before the calibration (deep sleep and the
  count right, the period 2.743 s for 3 s: the reason for it) and waits
  for a run with it; the LP beacon on a C6 waits for a board.

## 7. Tests

- `test/power/` (golden cases on the ESP32-C3): `ok_never.gyr`,
  `err_never.gyr` (§2), `warn_static.gyr` (§5), `kept.gyr` (`gyr ir`: the
  static's region, no warning), `err_region.gyr`, `err_region2.gyr` (§4),
  `err_core_c3.gyr` (`core.lp` on a part without named cores),
  `restart.gyr` (the reset causes 1, 5 and 3, the kept static initialised
  again after a software reset), `sim_nowake.gyr`, `sim_alarm.gyr` (the RTC
  model's refusals), `sim_slowclk.gyr` (an alarm at the nominal 136 kHz
  wakes after 0.906 s on the simulated 150 kHz RC_SLOW; `wake_after`'s 1 s,
  calibrated, is 1.000 s), and the two that would have caught §2.1's board
  findings: `sim_light.gyr` (task 59's sleep entry, `dg_wrap_force_pu` at
  its reset value: a light sleep, the core going on after the store, no
  reset) and `sim_nohost.gyr` (a record written right after the wake,
  before the host has the port again: lost); `sim_reject.gyr` (a sleep
  the RTC rejects); `run.sh` (wired as `esp:wake`): `wake.sh --dry-run`
  and check_wake.sh's refusals of bad logs; on the C6,
  `test/esp/lp/timer_wake.gyr` (the LP timer's wake, a kept static in
  lp_sram), `test/esp/lp/every.gyr` (`wake_every`: the wakes at 10, 20, 30
  ms however long each boot spins) and `test/esp/lp/shared_default.gyr`
  (a shared static without `in`);
- `test/hw/esp32c3/wake/` (a project: the wake counter, its `gyr size`
  golden): each boot waits for the host (`wait_host(2 s, 1 s)`), logs,
  waits for the record to be taken (`wait_sent`, 100 ms at most) and
  sleeps with `wake_every(3 s)`: a wake every 3 s, the console going and
  coming back each time. `test/hw/esp32c3/wake.sh --dry-run` runs it in
  the simulator for a cold boot and ten wakes (33 s) and checks the
  decoded log with `test/hw/check_wake.sh -p 3` (in the suite through
  `test/power/run.sh`); `test/hw/esp32c3/wake.run.sim`, the golden run.
  check_wake.sh judges what a host's timestamps can say: each record
  comes after the part woke and the host found and reopened the port
  again, a few hundred milliseconds that vary from wake to wake (about
  ±0.6 s on a SuperMini), so the mean period from wake 1 to the last
  must be within `-t` (3 %) of `-p`, each single period, the cold boot's
  to wake 1 too, only within `-b` (1 s). `run.sh` has it refuse a mean
  out of tolerance, a single period past the bound, and the board's
  uncalibrated run (2.743 s for 3 s), and pass a host's jitter;
- docs/sim_esp.md §15's cases for the deep-sleep model.
