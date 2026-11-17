# Sleep that resets — the specification of `src/power.c`, of `hal.power` on the ESP parts, and of the kept statics

Phase 3, task 59 (its sleep side). doc.pdf, "Cores in the manifest, and
sleep that resets": "Power modes carry a reset_on_wake flag where the
hardware forgets the main core's RAM; such a power.sleep has type never,
power.wake_cause() answers at the next boot, and only statics placed in
lp_ram (or another retained region) survive it." And under the LP-core
beacon: "mote check warns when a static is written before a
reset_on_wake sleep and not placed in a kept region."

| piece | where | what |
|---|---|---|
| the type `never` of a sleep that resets | `power_call_resets` in `src/power.c`, called by `src/check.c` at every call; `src/ir_lower.c` | §2 |
| `hal.power` on the ESP parts | `std/hal/power/power.esp.mt`, the manifests' hooks (`deep_sleep`, `wake_source`, `rtc_alarm`, `core_wake`) | §2, §3 |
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
same constant again (docs/manifest.md §26). Tests: `test/power/ok_never.mt`,
`test/power/err_never.mt` (the same with `Mode.LightSleep`: `expected
u32, found ()`).

`hal.power` on the ESP family (`std/hal/power/power.esp.mt`):

| function | what |
|---|---|
| `sleep(mode, wake_on)` | `Mode.DeepSleep`: the manifest's `deep_sleep(wake_on) -> never`; else the core's wfi (Idle; LightSleep too, for now: the clocks are not stopped, §6) |
| `wake_after(d: Duration)` | the timer that wakes the part from a sleep that resets, `d` from now: the manifest's `rtc_alarm(d)` (the C3's RTC main timer, the C6's LP timer target 0), which counts the slow clock (RC_SLOW, 136 kHz nominal) through the sleep |
| `wake_cause() -> Option<Wake>` | the manifest's `wake_source()`: after a wake, the wake source that ended the sleep as `wake_on` names it (the C3's `RTC_CORE` or `GPIO`; the C6's `core.lp` or `LP_RTC_TIMER`), None after a cold boot. doc.pdf: "power.wake_cause() answers at the next boot" |
| `wake(target: Wake)` | the manifest's `core_wake(target)`: on the C6's LP core, `power.wake(core.hp)` is the PMU's `lp_trigger_hp` (docs/cores.md §11); the C3's does nothing |
| `reset() -> never` | hal.cpu.restart (the manifest's RESET) |

The ESP family's `wake_cause()` gives the wake source, where the AVR and
Arm files give a `Cause` (a trap, the reset pin, …): on an ESP part the
question a program asks at boot is what woke it.

The C3's `deep_sleep` (ESP-IDF's `rtc_sleep_init` and `rtc_sleep_start`,
as far as a deep sleep needs them): RTC_CNTL_DIG_PWC's `dg_wrap_pd_en` (the
digital domain powered down), RTC_CNTL_WAKEUP_STATE's `wakeup_ena` from
`wake_on` (the RTC timer bit 3, GPIO bit 2), SLP_REJECT_CONF 0, the wake
and reject flags cleared, then RTC_CNTL_STATE0's `sleep_en`, and a loop.
Its `wake_source`: RTC_CNTL_RESET_STATE's `reset_cause_procpu` is 5
(DEEPSLEEP_RESET) on a wake, SLP_WAKEUP_CAUSE's bits say which. The C6's
(ESP-IDF's `pmu_sleep_start`): PMU_SLP_WAKEUP_CNTL2 the wake enables (the
LP timer bit 4, the LP core's request bit 11, as recalled from ESP-IDF's
`pmu_reg.h`; unchecked against the TRM), CNTL1 0, CNTL0's `sleep_req`;
LP_CLKRST_RESET_CAUSE's `reset_cause` is 5 on a wake, PMU_SLP_WAKEUP_STATUS0
says why. Neither part's sequence has run on a board.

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
RTC segments on a deep-sleep wake); Mote's startup does it itself, so the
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
core's never does. `mote ir` prints a static's region after its space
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
same. Tests: `test/power/warn_static.mt` (golden), `test/power/kept.mt`
(no warning when the static is in rtc_sram).

## 6. What stays out

- **LightSleep** on the ESP parts is the core's wfi: the RTC's light-sleep
  sequence (clocks stopped, the digital domain kept) is not written yet,
  and the simulator has no light sleep (docs/sim_esp.md §15).
- **GPIO wake from deep sleep** is in the C3's wake enables, and the
  simulator does not model the RTC GPIO's wake (only the RTC timer and,
  on the C6, the LP core's request and the LP timer wake it).
- **The slow clock's calibration**: RC_SLOW is taken at its nominal
  136 kHz; ESP-IDF measures it against the crystal. A board's period is
  within a few per cent of what the program asks.
- **The board runs**: the wake counter on a C3 SuperMini
  (`test/hw/esp32c3/wake.sh`, its log checked by `test/hw/check_wake.sh`)
  and the LP beacon on a C6 wait for the boards.

## 7. Tests

- `test/power/` (golden cases on the ESP32-C3): `ok_never.mt`,
  `err_never.mt` (§2), `warn_static.mt` (§5), `kept.mt` (`mote ir`: the
  static's region, no warning), `err_region.mt`, `err_region2.mt` (§4),
  `err_core_c3.mt` (`core.lp` on a part without named cores),
  `restart.mt` (the reset causes 1, 5 and 3, the kept static initialised
  again after a software reset), `sim_light.mt`, `sim_nowake.mt`,
  `sim_alarm.mt` (the RTC model's refusals); `run.sh` (wired as
  `esp:wake`): `wake.sh --dry-run` and check_wake.sh's refusals of bad
  logs; on the C6, `test/esp/lp/timer_wake.mt` (the LP timer's wake, a
  kept static in lp_sram) and `test/esp/lp/shared_default.mt` (a shared
  static without `in`);
- `test/hw/esp32c3/wake/` (a project: the wake counter, its `mote size`
  golden) and `test/hw/esp32c3/wake.sh --dry-run`, which runs it in the
  simulator for ten wake cycles and checks the decoded log with
  `test/hw/check_wake.sh` (in the suite through `test/power/run.sh`);
  `test/hw/esp32c3/wake.run.sim`, the golden run;
- docs/sim_esp.md §15's cases for the deep-sleep model.
