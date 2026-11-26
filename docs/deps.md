# Dependencies — `[deps]`, the git cache, `mote.lock`, `--locked`, `requires` and `tier`

This file is the spec of `src/deps.c` (Phase 2 task 44): a project's
`[deps]` table, path and git dependencies, the cache git dependencies are
fetched into, their entries in `mote.lock`, `--locked`, `mote check
--deps`, and the check of a package's `requires` and `tier` against the
target's capability set. The table itself is read by `ct_deps_load` in
`src/comptime_io.c`; `use NAME` reaches a dependency in
`find_module_named` (`src/module.c`). A package is docs/drivers.md §1;
the rest of `mote.lock` is docs/comptime.md §5. The code follows this
file; when they disagree, the code is wrong or this file is changed
first, in the same commit.

The plan (task 44): "[deps] name = { path = "…" } resolves relative to
mote.toml; { git = "…", tag = "…" } shells out to the git executable on
the machine (an optional external tool, not a library; without it only
path deps work and the error says so) into ~/.mote/deps/<hash>. A
dependency is a directory with a mote.toml and the same layout as a
stdlib driver; use drivers.x resolves to a [deps] entry before the stdlib
copy. mote.lock records the resolved commit of every git dependency beside
the comptime input hashes from Phase 1, and mote build --locked refuses to
resolve anything not in the lockfile. A driver's requires and tier are
checked at this point with the capability sets, with the error naming the
missing capability." doc.pdf: "use drivers.x resolves to the stdlib copy;
a [deps] x = "..." entry shadows it for the project, which is how a newer
or patched driver is tried before it is upstreamed"; "The same layout is
used by external packages in [deps] (registry or git), so a package
becomes a stdlib driver by moving its folder"; "a library builds on every
target whose capabilities cover its requirements, with the missing
capability named when they do not"; the capability table and the tier
presets of "Targets & tiers".

## 1. Where it runs

Every command that loads a project resolves its dependencies: `build`,
`check`, `sim PROG.mt`, `flash`, `test`, `size` (and `--driver`'s
examples), `stack`, `timing`, `ir`. `program_load_deps()` reads the
`[deps]` of the project's `mote.toml` after it has found the project and
before any `use` is bound, so a dependency is a module like any other
from then on. A program with no `mote.toml` has no dependencies. When
resolving reports an error, no `use` is bound and nothing after the
loader runs (`p->dep_errors`), so a missing dependency is one error, not
a cascade of `cannot find module`.

## 2. `[deps]`

```toml
[deps]
meter = { path = "../meter" }                    # a directory, relative to this mote.toml
sht40 = { path = "vendor/sht40" }                # shadows std/drivers/sht40
blink = { git = "https://example.org/blink.git", tag = "v1.0" }
ring  = { git = "../ring", rev = "0123…(40 hex digits)" }
```

One entry per line: `NAME = { key = "value", … }`. The keys:

| key | what |
|---|---|
| `path` | a directory, relative to the `mote.toml` that lists it (or absolute) |
| `git` | a repository: a URL (`https://…`, `file:///…`, `ssh://…`, `host:path`) or a local path, relative to the `mote.toml` (or absolute) |
| `tag` | with `git`: the tag to fetch |
| `rev` | with `git`: the commit, as its full id (40 hex digits, 64 in a SHA-256 repository) |

Exactly one of `path` and `git`; a git dependency has exactly one of
`tag` and `rev`. Refused, each at its line: `branch =` (a branch moves, so
a build would not be reproducible: pin a tag or a rev), a bare string (`x
= "1.0"`: a registry, which Phase 2 does not have), a key not in the
table, a `rev` that is not a full commit id, a name listed twice.

**The name** is the name `use` gives the package: a `-` in the key is a
`_` (doc.pdf's `my-sensor` is `use my_sensor`). It may not be `std` or
`drivers`, nor the name of a module of the standard library outside
`drivers/` (`std/NAME`: `hal`, `bytes`, …): only drivers are shadowed
(`dependency 'bytes' has the name of the standard library's module
std.bytes; only drivers (std/drivers/NAME) can be shadowed`). It may not be
the name of a module of the project (`dependency 'meter' clashes with the
project's own module meter`), unless that module is the same directory.

**A dependency** is a package (docs/drivers.md §1): a directory with a
`mote.toml` and a `src/`. A path that is not a directory, a directory
without a `mote.toml` or without a `src/`, are each an error at the entry
that names the path as written.

**Transitive dependencies.** A dependency's own `mote.toml` may have a
`[deps]` table; its entries resolve the same way, relative to that
`mote.toml` (inside a git checkout for a git dependency). The names form
one table for the whole program, since `use` resolves per program: a name
asked for twice must be the same package (the same directory for a path,
the same repository and tag or rev for git), else it is an error at the
second entry with a note at the first (`dependency 'meter' is asked for
twice, from different places`). The table holds at most `DEPS_MAX` = 32
packages.

**Cycles are refused.** Packages are layers: a dependency that leads back
to one that leads to it is an error naming the chain (`dependency cycle:
ping -> pong -> ping`), and so is a dependency that is the project itself.

## 3. `use NAME` and `use drivers.NAME`

`use NAME…` and `use drivers.NAME…` reach the dependency named NAME
before the project's own directories and the standard library: the
package's `src/` for `use NAME` and `use drivers.NAME`, and `src/REST`
below it for longer paths. So a `[deps] sht40` entry shadows
`std/drivers/sht40` for the whole program (doc.pdf's patched driver),
`use sht40` and `use drivers.sht40` alike, and both are one module (kept
by its canonical directory). Diagnostics in a path dependency's files
name them through the path as written (`../meter/src/meter.mt`); in a git
dependency's, by their place in the cache.

## 4. Git dependencies and the cache

**The cache** is `$MOTE_HOME/deps` (`MOTE_HOME` defaults to `~/.mote`;
the test suite points it at a temporary directory). A git dependency is
fetched into `$MOTE_HOME/deps/KEY`, where KEY is the first 16 hex digits
of the SHA-256 of

    git\n SOURCE \n tag|rev \n REF \n

with SOURCE the URL as written, or for a local repository its canonical
absolute path (so the same relative path in two projects is two
repositories). The entry is the clone's working tree, the package; the
commit it holds is in `KEY/.git/mote-commit` (one line). An entry is
valid when that file holds a commit id; it is never changed once made.

**A cache hit runs no git.** When `KEY/.git/mote-commit` exists, its
commit is the dependency's and git is not started (the suite proves it
with `GIT` naming a program that fails).

**A fetch** runs the `git` executable (the program `GIT` names, else `git`
on `PATH`) with `fork` and `execvp`: arguments are passed as they are,
never through a shell, and the URL goes after `--`. `GIT_TERMINAL_PROMPT=0`
is set, so a repository that asks for a password fails instead of
waiting.

- tag: `git -c advice.detachedHead=false clone --quiet --depth 1 --branch
  TAG -- SOURCE TMP`;
- rev: `git clone --quiet --no-checkout -- SOURCE TMP`, then `git -C TMP -c
  advice.detachedHead=false checkout --quiet --detach REV`;
- then `git -C TMP rev-parse HEAD` gives the commit (for a rev, it must be
  the rev).

TMP is a fresh `$MOTE_HOME/deps/.tmp-XXXXXX`; after the commit is
checked (below) and written to `TMP/.git/mote-commit`, TMP is renamed to
KEY. So an interrupted fetch leaves at most a `.tmp-` directory, never a
half entry; a failed fetch removes TMP; two builds fetching at once both
end with the one entry the first rename made.

**Without git** (`execvp` fails), a git dependency is an error that says
so: `dependency 'blink' is fetched with git, and git cannot be run
(git: No such file or directory; GIT names another program): without git
only path dependencies work`. Path dependencies and cache hits need no
git. A clone or checkout that fails is an error with git's last line of
output (`git could not fetch tag v9 of '../blink': fatal: Remote branch v9
not found in upstream origin`).

**The lock pins the commit** (§5): when `mote.lock` has an entry for the
dependency with the same source and tag or rev, the commit must be its
`commit`. A fetch that resolves the tag to another commit fails and leaves
no entry: `tag v1.0 of '../blink' is now commit 2f…, and mote.lock has
1a… (the tag moved since the lock was written): delete the dependency's
[[dep]] entry from mote.lock to take the new commit`. A cache entry at
another commit is the same error, naming the entry to remove.

**mote lsp** (docs/lsp.md §4, `no_lock`) never runs git and never writes
`mote.lock`: a git dependency not in the cache is an error at its entry
in `mote.toml` (`dependency 'blink' is not fetched yet, and mote lsp does
not fetch: run mote check or mote build once`). A cached one is used.

## 5. `mote.lock` and `--locked`

`mote.lock` (docs/comptime.md §5) has a `[[dep]]` entry for every
dependency, path and git, before the `[[read]]` entries, sorted by name
(and after them a `[[blob]]` entry for every declared blob, `[c] blobs`:
docs/esp.md §6):

```toml
# mote.lock: the dependencies and the files read at compile time, written by mote. Do not edit.
version = 1

[[dep]]
name = "blink"
git = "../blink"
tag = "v1.0"
commit = "0123456789abcdef0123456789abcdef01234567"

[[dep]]
name = "meter"
path = "../meter"
```

Sources are as written in the `mote.toml` that lists them (relative paths
stay relative), with no time stamps and no cache paths, so the file is the
same on every machine and byte-stable across builds. It is written as
before: when the run reports no error, only if there is something to
record or a lock exists, and only when the text changes; a dependency
removed from `[deps]` loses its entry at the next write. An entry
matches a dependency when the name, the kind, the source as written and
the tag or rev are equal.

**`--locked`** (every command of §1) refuses to resolve a dependency that
has no matching entry, path or git: `--locked: dependency 'meter' (path
"../meter") is not in mote.lock; run once without --locked to record it`,
at the entry. With every dependency matched, a build under `--locked` is
the build the lock describes: each git dependency at its locked commit,
from the cache or fetched and checked against it.

## 6. `mote check --deps`

Prints the dependency table as resolution leaves it, one line per
package, in the order they were found (the project's entries first):

```
deps     3 packages
meter    path ../meter
blink    git ../blink tag v1.0, commit 0123456789abcdef0123456789abcdef01234567, fetched into MOTE_HOME/deps/1f2e3d4c5b6a7980
nested   path ../nested (from meter)
```

`fetched` is a fetch in this run, `cached` a cache hit. With no `[deps]`:
`deps     none`.

## 7. `requires` and `tier` against the capability set

This section is the one spec of a package's `requires` and `tier`: the
grammar, the tier presets, the check and its messages. The capability
set they are checked against is the device manifest's `CAPS`
(docs/manifest.md §17); nothing else declares it.

**The capability set** is what the manifest's `CAPS: Caps` (`hal.device`)
and `DEVICE` declare, written in the grammar below and in this order:
`ram = SIZE` and `flash = SIZE` (`DEVICE.sram.size`, `DEVICE.flash.size`),
each flag of `CAPS` that is true (`softfloat`, `softfloat64`, `fpu32`,
`fpu64`, `exact-timing` for `exact_timing`, `datastacks`, `dma`, `radio`,
`usb`), `cores = N`, and `programs = ENGINE` when `CAPS.programs` is not
`""`. The three parts:

```
attiny85    ram = 512 B, flash = 8 KB, exact-timing, cores = 1
atmega328p  ram = 2 KB, flash = 32 KB, softfloat, softfloat64, exact-timing, datastacks, cores = 1
rp2040      ram = 264 KB, flash = 2 MB, softfloat, softfloat64, datastacks, dma, usb, cores = 2, programs = pio, accel.crc32
```

`mote device list`, `--manifest` and the messages below print it so.

**A requirement** is one string of `requires`; `a | b` is met when either
alternative is. The names are doc.pdf's: `ram`, `flash`, `softfloat`,
`softfloat64`, `fpu32`, `fpu64`, `exact-timing`, `datastacks`, `dma`,
`radio`, `usb`, `cores`, `programs`, `mmu`, `os`, `threads`, `gpu`, and
`accel.X`; `mmu`, `os`, `threads` and `gpu` are the hosts' (tier 3),
never met on a part. `accel.X` is an accelerator's: the set has
`accel.X` for each engine of the manifest's `ACCEL` (docs/manifest.md
§27, after `programs`: the RP2350's `accel.sha256, accel.rng,
accel.crc32`), and a project whose mote.toml says `[accel] X =
"software"` has it as `accel.X = software`, which `accel.X` does not
meet (`it requires accel.sha256, and mote.toml's [accel] sha256 =
"software" keeps the rp2350's engine out`): such a package refuses the
software fallback (docs/accel.md §7; `test/accel/requires_rp2350.mt`,
`err_requires.mt`, `strict_soft/`). The set prints `radio = [wifi, ble]`
where the manifest's RADIO says what the radio speaks (docs/manifest.md
§17).

| alternative | met when |
|---|---|
| `NAME` | the set has NAME; a bare `cores` is `cores >= 2` (doc.pdf: a multi-core part "has cores") |
| `ram >= SIZE`, `flash >= SIZE`, `cores >= N` | the part has at least that much (sizes as `[size]`'s: `1.2 KB`, `500 B`, `2 MB`, K = 1024) |
| `ram = SIZE`, `flash = SIZE`, `cores = N`, `programs = ENGINE` | the set has exactly that value |
| `hal.X` | always on the part; `hal.traits` must have a trait X (a part that cannot implement it fails to type-check where the program passes the bus) |
| `std.X` | always (a module of the standard library) |

**The tier presets** (doc.pdf's tier table, each including the ones below
it), in the same grammar; this one table is both what `tier = N` in a
package means and how a part's tier is computed (the highest preset its
set meets, `deps_tier`):

| tier | needs beyond the tier below |
|---|---|
| 0 | nothing |
| 1 | `ram >= 1 KB`, `softfloat`, `datastacks` |
| 2 | `ram >= 64 KB \| dma`, `cores >= 2 \| programs \| radio \| fpu32` |
| 3 | `ram >= 1 MB`, `mmu`, `os`, `threads`, `fpu32`, `fpu64` |

So the ATtiny85 is tier 0, the ATmega328P tier 1 and the RP2040 tier 2;
no manifest is tier 3.

**Two checks.** Every package the program loads is checked, dependencies
and standard library drivers alike (a module that is a package's `src/`
with its `mote.toml` beside it, docs/drivers.md §1), by `src/deps.c`:

1. *The grammar*, after the program is loaded and before names are
   resolved, whatever the part (with no device too): an alternative
   whose name is no capability (`unknown capability 'programz' in
   [package] requires (docs/deps.md §7 lists them)`), a `hal.X` that is
   no trait of `hal.traits` (`unknown trait 'hal.NoSuchBus' in [package]
   requires: hal.traits has no trait NoSuchBus`; `hal.traits` is loaded
   for it), or one written wrongly (`'ram > 1 KB' in [package] requires
   is written wrongly: a capability is compared with >= or =`; `'two' is
   not a number of cores`; `'lots' is not a size`; `dma takes no value`)
   is an error at the package's `requires`, one per requirement, and the
   program is not resolved after one (`deps_check_requires`).
2. *The part*, in the manifest pass (docs/manifest.md §1), the first that
   has the evaluated `CAPS`: each requirement the set does not meet, and
   a tier above the part's, is an error (`deps_check_caps`). On a host,
   the host manifest's `CAPS` after `host_check` (`caps_of_host`,
   `deps_check_host_caps`): its `HostCaps` has neither `exact_timing` nor
   `programs`, so a driver that requires them is refused by name
   (docs/hal_linux.md §1). Without a device or host manifest there is
   nothing to check against and nothing is checked; a manifest without
   `CAPS` has the set `ram`, `flash`.

**The error** is at the `use` that brings the package in (the root
module's first, else any; at the key when there is none), names the
package, the target, the requirement and what is missing, with a note at
`requires` (or `tier`) in the package's `mote.toml` (shown through the
dependency's path, a package of std through std's path as given, as in
`../../std/drivers/ws2812/mote.toml`, else from the current directory):

```
main.mt:3:5: error: package 'pixels' cannot be used on the attiny85: it requires programs, and the attiny85 does not have programs (it has: ram = 512 B, flash = 8 KB, exact-timing, cores = 1)
```

`ram >= 1.2 KB` unmet says `the attiny85 has ram = 512 B`; an alternative
unmet says `and the attiny85 has none of them`; a tier lists every
requirement of its presets and those the target lacks (`tier 1 needs ram
>= 1 KB, softfloat, datastacks, and the attiny85 lacks …`). One error per
unmet requirement and one for the tier.

## 8. Tests

| test | what |
|---|---|
| `test/deps/app/` | a project with path dependencies: `meter`, its own `gauge` (transitive), and an `sht40` that shadows `std/drivers/sht40` for `use drivers.sht40`; `--deps`; its committed `mote.lock` (and `meter/`'s, a package checked as a project) |
| `test/deps/caps/`, `caps_tier/`, `caps_ram/`, `caps_ok/`, `caps_mega/`, `caps_rp2040/`, `err_cap_unknown/` | `requires = ["programs"]` refused on the ATtiny85 with that word (the plan's case); tier 1; `ram >= 1.2 KB`; `programs \| exact-timing`, `hal.I2cBus`, `flash >= 8 KB` and the stdlib SHT40 met; tier 1 on the ATmega328P; `programs` and tier 1 met on the RP2040 (`--target rp2040`, `--deps`, `--locked` against its committed `mote.lock`); an unknown capability and a trait hal.traits lacks |
| `test/hal_linux/err_caps.mt` | on linux-aarch64: a package requiring `exact-timing` (the DHT22 stand-in `dht22/`) and std's `ws2812` refused by name, std's `sht40` accepted (docs/hal_linux.md §1) |
| `test/manifest/caps/` | packages beside the program (`fast`: tier 2, `dma`, `cores >= 2`, `programs \| fpu32`; `soft`: tier 1; `odd`: requirements written wrongly) on the three parts: refused on the ATtiny85 and the ATmega328P, accepted on the RP2040 (`ok_rp2040`); `mote device list` with a program (`list.mt`, docs/manifest.md §18) |
| `test/deps/err_missing/`, `err_clash/`, `err_cycle/`, `err_self/`, `err_toml/`, `err_locked/` | a missing path, no `mote.toml`, no `src/`; clashes (std module, `std`, a project module, one name from two places); a cycle (`ping`, `pong`); the project as its own dependency; what `[deps]` refuses (`branch =`, a registry string, git without a pin, a short rev, unknown keys, path and git, a name twice, subtables); `--locked` without the entry |
| `test/deps.sh` | git (skipped without it): a project with a path and a git dependency at a tag builds; `mote.lock` byte-stable and not rewritten across two builds; the second build a cache hit with `GIT` failing; `--locked` with and without the entry and with a changed tag; a moved tag refused (and no cache entry left); git missing, and path dependencies without it; a bad tag; `rev =`; a `file://` URL; `mote check --deps`; mote lsp with an unfetched dependency (`test/deps/lsp/unfetched.lsp`) |

## 9. Limits

`DEPS_MAX` (32 packages in a program), `CT_MAX_DEPS` (32 entries in one
`[deps]` table). Each is an error that names it. A package lists at most
`CT_MAX_PKG` (16) requirements (docs/drivers.md §1).

Not in Phase 2: a registry (`x = "1.0"`), `branch =`, `mote update`
(delete an entry from `mote.lock` to move a tag), features of a dependency,
a dependency in a subdirectory of a repository, submodules.
