#!/bin/sh
# The test suite: unit tests, the comptime reproducibility check, and the
# golden cases (every test/**/*.gyr; see test/golden.sh for the directives
# and the // error@LINE: annotations). Exits non-zero if anything fails.
#
#   ./test/run.sh             build into build-sh/ (meson, test/meson.sh) and run
#   UPDATE=1 ./test/run.sh    rewrite the golden .expected files
#   ./test/run.sh test/roots  golden cases under one path only
#   ./test/run.sh gui game    the named groups only: a name selects the group
#                             of that name, NAME:* and *:NAME (gui runs gui
#                             and gyr_test:gui; unit runs every unit:*;
#                             golden the whole golden runner). Paths and
#                             names mix: the paths go to the golden runner.
#
# The groups below and the golden cases run at once on JOBS workers (the
# golden runner on JOBS of its own); the results print in this file's order.
#
# env: OUT  build directory (default build-sh); DEBUG=1, COVERAGE=1, CC,
#           CFLAGS and GYR_C_DECODER=1 choose its options (test/meson.sh).
#      JOBS groups (and golden cases) run at once (default: the machine's
#           processors; JOBS=1 runs them one after another)
#      GYR_BUILT=1  OUT is a meson build directory already built (meson
#           test runs the suite so)
#      SHARD=K/N  run the K-th of N parts (1 <= K <= N): the groups dealt
#           by weight, slowest first, to the lightest part, and every N-th
#           golden case (test/golden.sh); the N parts together run what
#           the suite without SHARD runs (CI runs the DEBUG=1 suite so)

set -u

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

OUT=${OUT:-$root/build-sh}
case $OUT in /* | [A-Za-z]:/*) ;; *) OUT=$root/$OUT ;; esac
export OUT

if [ "${GYR_BUILT:-0}" != 1 ]; then
	. "$root/test/meson.sh"
	meson_build "$OUT" || { echo "run.sh: build failed" >&2; exit 2; }
fi

# The cache (docs/cache.md §1) of every gyr the suite runs, in one
# directory that goes when the suite ends: so that no project of the tree
# gets a .gyr/cache, and every golden case runs with the cache on (and
# warm where cases share modules); test/cache/run.sh runs them cold, warm
# and without it and compares.
own_cache=
if [ -z "${GYR_CACHE:-}" ]; then
	GYR_CACHE=$(mktemp -d "${TMPDIR:-/tmp}/gyr-cache.XXXXXX") || exit 2
	export GYR_CACHE
	own_cache=1
fi

# Windows (Git for Windows' or MSYS2's sh): gyr is a Windows program, and
# the shell hands it /tmp/x as C:/Users/.../Temp/x, which it prints back so;
# TMPDIR in that form gives the scripts' mktemp directories the one name
# both see. win is set for the groups below that Windows cannot run.
win=
case $(uname -s) in
MINGW* | MSYS* | CYGWIN*)
	win=1
	TMPDIR=$(cygpath -m "${TMPDIR:-/tmp}")
	export TMPDIR
	;;
esac

JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
case $JOBS in '' | *[!0-9]* | 0) JOBS=4 ;; esac
export JOBS

shard_k=1
shard_n=1
if [ -n "${SHARD:-}" ]; then
	shard_k=${SHARD%%/*}
	shard_n=${SHARD#*/}
	case $shard_k:$shard_n in
	*[!0-9:]* | :* | *: | 0*) shard_k=0 ;;
	esac
	if [ "$shard_k" -lt 1 ] || [ "$shard_k" -gt "$shard_n" ]; then
		echo "run.sh: SHARD='$SHARD' is not K/N with 1 <= K <= N" >&2
		exit 2
	fi
	export SHARD
fi

# The queue: job N is $q/N.name and the command $q/N.sh; a worker claims it
# by making $q/N.claim (mkdir is atomic), writes its output to
# $OUT/NAME.log, then its exit status to $q/N.rc.
q=$(mktemp -d "${TMPDIR:-/tmp}/gyr-run.XXXXXX") || exit 2
pids=
cleanup() {
	for f in "$q"/*.pid; do
		[ -f "$f" ] && kill "$(cat "$f")" 2>/dev/null
	done
	[ -n "$pids" ] && kill $pids 2>/dev/null
	rm -rf "$q"
	[ -n "$own_cache" ] && rm -rf "$GYR_CACHE"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

njobs=0

# The arguments: paths for the golden runner, names for the groups.
: >"$q/paths"
: >"$q/select"
: >"$q/matched"
for a in "$@"; do
	case $a in
	*/* | *.gyr | *.sim) printf '%s\n' "$a" >>"$q/paths" ;;
	*) printf '%s\n' "$a" >>"$q/select" ;;
	esac
done

# Whether the group NAME runs: every group when no names were given and
# no paths either; else those the names select.
selected() {
	if [ ! -s "$q/select" ]; then
		[ ! -s "$q/paths" ]
		return
	fi
	while IFS= read -r w; do
		case $1 in "$w" | "$w":* | *:"$w") return 0 ;; esac
	done <"$q/select"
	return 1
}

# One argument as the shell reads it back.
quote() {
	case $1 in
	*\'*) printf "'%s' " "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")" ;;
	*) printf "'%s' " "$1" ;;
	esac
}

# A group Windows cannot run, with the reason, in place of run on Windows:
# reported as "skip  NAME: REASON", neither passed nor failed.
skip() {
	selected "$1" || return 0
	printf '%s\n' "$1" >>"$q/matched"
	njobs=$((njobs + 1))
	printf '%s\n' "$1" >"$q/$njobs.name"
	printf '%s\n' "$2" >"$q/$njobs.why"
	echo 'exit 0' >"$q/$njobs.sh"
}

# run on POSIX, skip (with the reason first) on Windows
posix() {
	why=$1
	shift
	if [ -n "$win" ]; then
		skip "$1" "$why"
	else
		run "$@"
	fi
}

run() {
	selected "$1" || return 0
	printf '%s\n' "$1" >>"$q/matched"
	njobs=$((njobs + 1))
	printf '%s\n' "$1" >"$q/$njobs.name"
	shift
	{
		printf 'exec '
		for a in "$@"; do
			quote "$a"
		done
		echo
	} >"$q/$njobs.sh"
}

if [ -s "$q/select" ] || [ ! -s "$q/paths" ]; then
	# every test/unit/test_*.c built: meson globs nothing, so one missing
	# from meson.build's unit_tests is named here, not skipped
	# (on Windows less unit_tests_posix in meson.build: their fakes are POSIX's)
	run unit:listed sh -c 'for c in "$1"/test/unit/test_*.c; do
		t=$(basename "$c" .c)
		case " $3 " in *" ${t#test_} "*) continue ;; esac
		[ -x "$2/$t" ] || { echo "$t is not built: add it to unit_tests in meson.build"; exit 1; }
	done' sh "$root" "$OUT" "${win:+dap esp flash rsp sim_net}"
	run unit:arena "$OUT/test_arena"
	run unit:intern "$OUT/test_intern"
	run unit:path "$OUT/test_path"
	run unit:types "$OUT/test_types"
	run unit:lex "$OUT/test_lex" "$root/test/lex/tokens.gyr"
	run unit:parse "$OUT/test_parse" "$root/test"
	run unit:resolve "$OUT/test_resolve" "$root/test/resolve"
	run unit:comptime "$OUT/test_comptime" "$root/test/comptime" "$root/std"
	run unit:manifest "$OUT/test_manifest" "$root/test/manifest" "$root/std"
	run unit:ir "$OUT/test_ir" "$root/test/ir"
	run unit:opt "$OUT/test_opt" "$root/test/opt"
	run unit:sim "$OUT/test_sim" "$root/test/sim/isa.txt"
	run unit:sim_cm "$OUT/test_sim_cm" "$root/test/sim/cm/isa.txt"
	run unit:guard "$OUT/test_guard"
	# the RV32 cores of the same machine (docs/sim_rv32.md §11)
	run unit:sim_rv32 "$OUT/test_sim_rv32" "$root/test/sim/rv32/isa.txt"
	# the simulator's network device and its host on a descriptor (docs/sim_net.md)
	posix "its host is a POSIX descriptor" unit:sim_net "$OUT/test_sim_net"
	# the RV32 backend's table of compressed forms (docs/rv32.md §13)
	run unit:rv32 "$OUT/test_rv32"
	# and the PIO engine's dumps against its disassembler (docs/program.md §12.5)
	run unit:sim_pio "$OUT/test_sim_pio" "$root/test/sim/pio/pio.txt" \
		$(grep -l '^  pio: ' "$root"/test/program/*.expected "$root"/test/program/pio/*.expected)
	posix "its fakes are pseudo-terminals" unit:flash "$OUT/test_flash"
	run unit:fmt "$OUT/test_fmt"
	# the same cases against the C decoder, where meson.build linked the one in
	# Gyr into gyr (docs/fmt.md §10.3)
	[ -x "$OUT/test_fmt_c" ] && run unit:fmt_c "$OUT/test_fmt_c"
	# LEB128 and the DWARF line program against the ELF reader (docs/debug.md §10).
	run unit:dwarf "$OUT/test_dwarf"
	# The relocatable object and archive writer against the linker's reader
	# (docs/export.md §9).
	run unit:elf_obj "$OUT/test_elf_obj"
	# UF2 files, the drive's checks, and the boot ROM's CRC over the first
	# 256 bytes of an image gyr builds (docs/flash.md §9).
	run unit:uf2 "$OUT/test_uf2" "$OUT/gyr" "$root/test/thumb/blink/blink.gyr"
	# SHA-256 against FIPS 180-4's examples; the bignum, RSA keys, RSASSA-PSS
	# against NIST's and Wycheproof's vectors, the Secure Boot V2 block
	# (docs/crypto.md §9).
	run unit:sha256 "$OUT/test_sha256"
	run unit:rsa "$OUT/test_rsa" "$root/test/crypto/pss.txt" "$root/test/crypto/test3072.pem" \
		"$root/test/crypto/test3072.pk8.pem" "$root/test/crypto/test3072.pub.pem"
	# CMSIS-DAP against the fake probe and part: every layer, the faults, the
	# RP2 flash algorithm, the sysfs scan and the CDC port (docs/flash.md §10.9).
	posix "its fake probe is a POSIX peer" unit:dap "$OUT/test_dap" "$root/std"
	# The ESP32 image and partition table against bytes worked out from
	# Espressif's documentation, MD5, SLIP and the ROM loader's packets, and
	# Espressif's own bootloader read back (docs/esp.md §10).
	posix "its fake ROM loader is a pseudo-terminal" unit:esp "$OUT/test_esp" "$root"
	# Signed ESP images: the secure padding by hand, the signature sector made,
	# extended and read back, every field changed in turn, the key file's
	# rules (docs/esp.md §13.9).
	run unit:esp_secure "$OUT/test_esp_secure" "$root"
	# gyr fuse's decoder, dumps and dry-run checks against eFuse words worked
	# out from esptool's esp32c3.yaml; the C3's table; the eFuse write guard
	# (docs/esp.md §14.7).
	run unit:fuse "$OUT/test_fuse" "$root/std"
	# Phase 4's host back ends and images: the AArch64 and x86-64 encoders
	# (against llvm-objdump when LLVM is there), the x86-64 back end's ELF
	# files (llvm-readelf), ELF64, PE32+, DWARF 64 (llvm-dwarfdump --verify),
	# Mach-O with its ad hoc signature (run natively, with otool and
	# codesign, on an Apple Silicon Mac; skipped elsewhere), and the IR cache
	# (docs/host.md, docs/x64.md, docs/pe.md, docs/dwarf64.md, docs/cache.md).
	run unit:a64_enc "$OUT/test_a64_enc"
	# every form of the AArch64 encoder: the words LLVM's assembler made of
	# their text and llvm-objdump's listing, committed (test/a64/objdump.sh
	# made it); every entry point of src/a64_enc.h called
	run unit:a64_forms "$OUT/test_a64_forms" "$root/src/a64_enc.h" "$root/test/a64/forms.objdump"
	# every case of the x86-64 encoder: the bytes LLVM's assembler made of
	# their text and llvm-objdump's mnemonics, committed (test/x64/objdump.sh
	# made it); every entry point of src/x64_enc.h called
	run unit:x64_enc "$OUT/test_x64_enc" "$root/src/x64_enc.h" "$root/test/unit/test_x64_enc.c" \
		"$root/test/x64/forms.objdump"
	run unit:elf64 "$OUT/test_elf64"
	run unit:pe "$OUT/test_pe"
	run unit:dwarf64 "$OUT/test_dwarf64"
	run unit:macho "$OUT/test_macho"
	# the ad hoc signature of a fixed Mach-O against test/sign/adhoc.txt and
	# the codesign lines recorded in it (test/sign/fixture.sh made it)
	run unit:sign "$OUT/test_sign" "$root/test/sign/adhoc.txt"
	run unit:cache "$OUT/test_cache"
	# meson install's share/gyr/std and share/gyr/lib (tools/install_tree.sh):
	# no caches, and an installed gyr finds lib = "NAME" beside its std
	run install sh "$root/test/install/run.sh" "$OUT/gyr" "$root"
	# tools/svd2gyr against a miniature SVD (docs/manifest.md §16.4).
	run tools:svd2gyr sh "$root/test/svd2gyr.sh" "$OUT"
	run tools:jsonpack sh "$root/test/jsonpack.sh" "$OUT"
	run ir_corpus sh "$root/test/ir_corpus.sh" "$OUT/gyr" "$root"
	run sim_corpus sh "$root/test/sim_corpus.sh" "$OUT/gyr" "$root"
	# Every program the RP2040 accepts, built by the Thumb backend and run
	# in the Cortex-M simulator (docs/thumb.md §13).
	run thumb_corpus sh "$root/test/thumb_corpus.sh" "$OUT/gyr" "$root"
	run thumb_corpus:rp2350 sh "$root/test/thumb_corpus.sh" "$OUT/gyr" "$root" rp2350
	# Phase 1's simulator cases on the Cortex-M simulator with the AVR's
	# expectations (docs/thumb.md §13), the AVR-specific ones counted.
	run cm_corpus sh "$root/test/cm_corpus.sh" "$OUT/gyr" "$root"
	run cm_corpus:rp2350 sh "$root/test/cm_corpus.sh" "$OUT/gyr" "$root" rp2350
	# The same corpus on the RV32 backend's three test parts (docs/rv32.md
	# §13): every program built and run, gyr timing against --profile, the
	# simulator cases with the AVR's expectations, exclusions by reason.
	run rv_corpus:full sh "$root/test/rv_corpus.sh" "$OUT/gyr" "$root" full
	run rv_corpus:noa sh "$root/test/rv_corpus.sh" "$OUT/gyr" "$root" noa
	run rv_corpus:e sh "$root/test/rv_corpus.sh" "$OUT/gyr" "$root" e
	# the same corpus on the ESP32-C3 itself (Phase 3 task 56, docs/rv32.md §13)
	run rv_corpus:c3 sh "$root/test/rv_corpus.sh" "$OUT/gyr" "$root" c3
	# the RV32 listing against llvm-objdump (skipped without LLVM)
	run rv32:objdump sh "$root/test/rv32/objdump.sh" "$OUT/gyr" "$root"
	run comptime_repro sh "$root/test/comptime_repro.sh" "$OUT/gyr" "$root"
	posix "its fakes are a shell script avrdude, a FIFO and a pseudo-terminal" flash sh "$root/test/flash.sh" "$OUT/gyr" "$root" "$OUT/test_flash"
	# gyr build's UF2 file booted in the simulator through the second stage,
	# and gyr flash by copy to a fake BOOTSEL drive (docs/flash.md §9).
	run flash:uf2 sh "$root/test/uf2.sh" "$OUT/gyr" "$root"
	# gyr flash through a CMSIS-DAP probe, gyr debug's probe server and the
	# USB CDC monitor against the fake probe and part (docs/flash.md §10.9, §11.4).
	posix "the fake probe (test_dap) is a POSIX peer" flash:dap sh "$root/test/dap.sh" "$OUT/gyr" "$root" "$OUT"
	# gyr flash's esp programmer against the fake ROM loader: three images read
	# back, the wrong chip, faults, --monitor; declared blobs and gyr.lock; the
	# dumps and plans (docs/esp.md §10).
	run flash:esp sh "$root/test/esp.sh" "$OUT/gyr" "$root" "$OUT"
	# gyr fuse --read and --dry-run on the fixtures and the fake ROM loader's
	# eFuse, the refusals, and no eFuse write anywhere (docs/esp.md §14.7).
	posix "the fake ROM loader (test_esp) is a pseudo-terminal" flash:fuse sh "$root/test/fuse.sh" "$OUT/gyr" "$root" "$OUT"
	# Git dependencies against repositories made on the fly (docs/deps.md §8).
	run deps sh "$root/test/deps.sh" "$OUT/gyr" "$root"
	# The linker against arm-none-eabi-ld and ld.lld on the committed fixtures,
	# the RV32 crc32 on the RV32 simulator, gyr link's dumps, map and refusals
	# (docs/link.md §9).
	run link sh "$root/test/link/run.sh" "$OUT/gyr" "$root"
	# The blob OS layer (docs/blob_osi.md §8): the ESP32-C3 controller's
	# unresolved lists, its link, the C half on the RV32 simulator, symbol
	# files and [c] blob_heap; and the BLE board script's --dry-run.
	run blob_osi sh "$root/test/blob_osi/run.sh" "$OUT/gyr" "$root"
	run blob_osi:ble env GYR="$OUT/gyr" sh "$root/test/hw/esp32c3/ble.sh" --dry-run
	# The Wi-Fi driver on the layer (docs/wifi.md §10): the unresolved lists, its
	# link, the headers' MD5s, the layouts; and the web-server gate's --dry-run:
	# the server and 64 clients on the C3's simulator, the test client against
	# its stand-in, each log checked by check_http.sh (docs/wifi.md §9).
	run wifi sh "$root/test/wifi/run.sh" "$OUT/gyr" "$root"
	run wifi:http env GYR="$OUT/gyr" sh "$root/test/hw/esp32c3/http.sh" --dry-run
	# The BLE beacon gate (docs/beacon.md §6): its size beside the blob against
	# bench/gates.txt, its flash plan, the simulator's frames checked by
	# check_beacon.sh against the committed ten-minute log, and the
	# checker's refusals.
	run esp32c3:beacon env GYR="$OUT/gyr" sh "$root/test/hw/esp32c3/beacon.sh" --dry-run
	run esp32c3:beacon_sleep env GYR="$OUT/gyr" sh "$root/test/hw/esp32c3/beacon.sh" --sleep --dry-run
	# gyr build --lib on both parts: the archive, the header, the relink, Gyr
	# calling the library, the C program on the simulator (docs/export.md §8).
	run export sh "$root/test/export/run.sh" "$OUT/gyr" "$root"
	# gyr crypto's files and refusals, and its RSA-PSS against OpenSSL's each
	# way (skipped without openssl) (docs/crypto.md §9).
	run crypto sh "$root/test/crypto/run.sh" "$OUT/gyr" "$root"
	run crypto:openssl sh "$root/test/crypto/openssl.sh" "$OUT/gyr" "$root"
	run hw sh "$root/test/hw.sh" "$OUT/gyr" "$root"
	# The Picos' gate without a board (docs/hw.md §13): the echo's sequence in the
	# simulator on both parts, its logs and check_echo.sh, echo_host against a
	# fake board on a pty, and test/hw/pico.sh --dry-run.
	posix "echo_host is a POSIX program (select, pseudo-terminals)" hw:pico sh "$root/test/hw_pico.sh" "$OUT/gyr" "$root"
	# The self-tests a board runs with nothing but USB (docs/hw.md §15): each on
	# the RP2040 too, and test/hw/selftest.sh --dry-run on a fake drive and board.
	run hw:selftest sh "$root/test/hw/selftest/run.sh" "$OUT/gyr" "$root"
	# The PIO model's timing over its VCD, WS2812 among it (docs/sim_pio.md §10).
	run pio:timing sh "$root/test/sim/pio/timing.sh" "$OUT/gyr" "$root"
	# Affine DMA on both parts: UART over DMA with the core asleep, RX,
	# a copy, a cancelled wait, a PIO stream fed by DMA, the model's
	# registers, the profile, the write hook and the cache hooks
	# (docs/dma.md §9).
	run dma sh "$root/test/dma/run.sh" "$OUT/gyr" "$root"
	# The cpu engine against PIO, VCD against VCD (docs/program.md §17.9).
	run program:cpu sh "$root/test/program/cpu/compare.sh" "$OUT/gyr" "$root"
	run program:cpu_rp2350 sh "$root/test/program/cpu/compare.sh" "$OUT/gyr" "$root" rp2350
	# The cpu engine's isr mode on each part (docs/program.md §17.11).
	run program:isr sh "$root/test/program/cpu/isr.sh" "$OUT/gyr" "$root" m328p
	run program:isr_rp2040 sh "$root/test/program/cpu/isr.sh" "$OUT/gyr" "$root" rp2040
	run program:isr_rp2350 sh "$root/test/program/cpu/isr.sh" "$OUT/gyr" "$root" rp2350
	# Scripted LSP sessions (docs/lsp.md §7): test/lsp/*.lsp against .expected.
	run lsp sh "$root/test/lsp.sh" "$OUT/gyr" "$root"
	# Test and benchmark discovery across large directory trees.
	run discovery sh "$root/test/testing/discovery.sh" "$OUT/gyr"
	# The standard library's own tests (docs/tools.md §2): every
	# std/**/tests directory, built and run in the simulator (the AHT20
	# and BMP280 drivers', std/drivers/*/tests, among them).
	run gyr_test:std "$OUT/gyr" test "$root/std"
	# the same tests on the Cortex-M simulator (docs/tools.md §2.6)
	run gyr_test:std_rp2040 "$OUT/gyr" test "$root/std" --target rp2040
	run gyr_test:std_rp2350 "$OUT/gyr" test "$root/std" --target rp2350
	# and on the nRF52840's Cortex-M4F the suites that rest on no RP2 block
	# (its GPIO and UART are test/nrf52840's golden cases)
	run gyr_test:std_nrf52840 "$OUT/gyr" test "$root/std/bytes" "$root/std/collections" \
		"$root/std/crc16" "$root/std/crypto" "$root/std/drivers/aht20" "$root/std/drivers/bmp280" \
		"$root/std/drivers/ssd1306" \
		"$root/std/encoding" "$root/std/exec/full" "$root/std/fmt" "$root/std/hal/timer" \
		"$root/std/math" "$root/std/str" "$root/std/test" "$root/std/time" --target nrf52840
	# the accelerated traits' tests on the ESP32-C3, whose SHA, AES and RNG
	# engines they then run on (docs/accel.md §9)
	run gyr_test:accel_esp32c3 "$OUT/gyr" test "$root/std/crypto" "$root/std/math/crc32" --target esp32c3
	# The AHT20, BMP280, SSD1306 and ws2812 drivers' bytes in their examples against their [size] budgets
	# (docs/drivers.md §4): exit 1 over budget.
	run size_driver:aht20 "$OUT/gyr" size --driver aht20 --std "$root/std"
	run size_driver:bmp280 "$OUT/gyr" size --driver bmp280 --std "$root/std"
	run size_driver:ssd1306 "$OUT/gyr" size --driver ssd1306 --std "$root/std"
	run size_driver:ws2812 "$OUT/gyr" size --driver ws2812 --std "$root/std"
	# The ws2812 driver and the Phase 2 gate in the simulators (docs/drivers.md
	# §9, docs/hw.md §14): the cpu engine's and PIO's timelines compared, the
	# two-core example on both parts with its evidence, the IR, check_ws2812.sh.
	run drivers:ws2812 sh "$root/test/drivers/ws2812/run.sh" "$OUT/gyr" "$root"
	# return e from f against the same parser with '?' (docs/calls.md §5):
	# the two ATtiny85 images within a few bytes.
	run size:return_from sh "$root/test/return_from/size.sh" "$OUT/gyr" "$root"
	# Pool(T, N, gen) against Pool(T, N) (docs/bytes.md §5.2): one byte
	# per slot and one per link of RAM, and nothing when gen is absent.
	run size:pools sh "$root/test/pools/size.sh" "$OUT/gyr" "$root"
	# The guards (docs/security.md §9): the no-guard builds byte-identical to the
	# compiler's before task 66, and what the guards cost, against bytes.txt.
	run security sh "$root/test/security/run.sh" "$OUT/gyr" "$root"
	# The Phase 2 gate's rehearsal (docs/exec.md §13.1): a data stack, a PIO
	# program, the executor and a log in one RP2040 project, as gate.uf2.
	run rp2040:gate sh "$root/test/rp2040/gate.sh" "$OUT/gyr" "$root"
	# test/rp2040's programs and the gate on the RP2350, with the gate's
	# numbers: blink <= 400 B, echo <= 900 B, gate <= 4 KB (docs/thumb.md §13).
	run rp2350 sh "$root/test/rp2350/run.sh" "$OUT/gyr" "$root"
	# The RP2350's Hazard3 cores (docs/hw.md §17): the gate's programs against
	# the rv_ lines, the two-core gate on both Hazard3 cores, rv32e's sizes.
	run rp2350:riscv sh "$root/test/rp2350_riscv/run.sh" "$OUT/gyr" "$root"
	# The full executor on the RP2040 and the RP2350 (docs/exec.md §14.10):
	# the three tasks in 3 KB, idle above 99 % asleep, storm, server, select.
	run exec:full sh "$root/test/exec/full/run.sh" "$OUT/gyr" "$root"
	# std.net (docs/net.md §10, §11): the stack's RAM at 16 connections <= 30 KB,
	# the echo server over the loopback device, a lossy one, the malformed frames.
	run net sh "$root/test/net/run.sh" "$OUT/gyr" "$root"
	run net:size env GYR="$OUT/gyr" sh "$root/bench/net.sh"
	# The simulator's network device (docs/sim_net.md §7): test/net/netclient.c's
	# DHCP server, pings, a TCP echo over 32 connections, 60 s of malformed frames,
	# over --net fd:3; the stack's RAM at 16 connections on the RISC-V cores.
	posix "netclient is a POSIX program (sockets)" net:host sh "$root/test/net/host/run.sh" "$OUT/gyr" "$root"
	# The priority executors on both parts (docs/exec.md §15.8): a high task's
	# latency under a spinning one, the three-level stack against the watermark.
	run exec:prio sh "$root/test/exec/prio/run.sh" "$OUT/gyr" "$root"
	# Core blocks on both parts (docs/cores.md §10): frames through a ring at four
	# speed pairs, the FIFO awaited asleep, size and stack per core, the write hook.
	run cores sh "$root/test/cores/run.sh" "$OUT/gyr" "$root"
	# Phase 3 task 59 (docs/cores.md §11, docs/power.md §7): the ESP32-C6's
	# LP-core beacon in the simulator, its VCD checked; the C3's wake
	# counter for ten deep sleeps (wake.sh --dry-run) and check_wake.sh.
	run esp:lp sh "$root/test/esp/lp/run.sh" "$OUT/gyr" "$root"
	run esp:wake sh "$root/test/power/run.sh" "$OUT/gyr" "$root"
	# Core blocks with executors of their own on both parts (docs/cores.md §10): two
	# executors, interrupts per core, Spsc both ways, the shared Channel and Watch.
	run cores:exec sh "$root/test/cores/exec/run.sh" "$OUT/gyr" "$root"
	# Every data-stack program on the ATmega328P, the RP2040 and the RP2350, with the
	# write hook on (docs/stacks.md §9).
	run stacks:sim sh "$root/test/stacks/run.sh" "$OUT/gyr" "$root"
	# Every variable-mode program on the three parts, write hook on (docs/enums.md §10).
	run enums:sim sh "$root/test/enums/run.sh" "$OUT/gyr" "$root"
	# The ELF files read by readelf and objdump, line tables against goldens
	# (skipped without a readelf), and a debugger stopping at a source line
	# of the gate through gyr sim --gdb (docs/debug.md §10).
	run debug:readelf sh "$root/test/dwarf.sh" "$OUT/gyr" "$root"
	posix "test_rsp and gyr debug --sim need POSIX (fork)" debug:gdb sh "$root/test/debug.sh" "$OUT/gyr" "$root" "$OUT"
	# The host images' DWARF and gyr debug on them: the verifier, the dumps,
	# readelf, gdb and lldb stopped in serve (docs/debug.md §14.8).
	run debug:host sh "$root/test/debug/host.sh" "$OUT/gyr" "$root"
	# std.http's reader against the corpus of 40 raw requests, in three
	# chunkings, on both parts (docs/http.md §8.2), and the buffer formatter's
	# flash cost against its kilobyte (docs/fmt.md §9.5).
	run http:corpus sh "$root/test/http/run.sh" "$OUT/gyr" "$root"
	run http:corpus_rp2350 sh "$root/test/http/run.sh" "$OUT/gyr" "$root" rp2350
	# WebSocket clients and servers over real sockets and in-memory streams.
	run gyr_test:ws "$OUT/gyr" test --host native "$root/std/ws" "$root/test/ws/lengths.gyr"
	run ws:tls "$OUT/gyr" test --host native "$root/test/ws/wss/secure.gyr"
	posix "loopback peers use POSIX process handling" ws:reconnect sh "$root/test/ws/reconnect/run.sh" "$OUT/gyr" "$root"
	posix "loopback peers use POSIX process handling" ws:loopback sh "$root/test/ws/run.sh" "$OUT/gyr" "$root"
	run size:fmt_write sh "$root/test/fmt/write/size.sh" "$OUT/gyr" "$root"
	# The decoder swap (docs/fmt.md §10.4): --monitor byte-identical with the C
	# decoder (stage 0, $OUT/gyr-c) and the Gyr one on the committed captures,
	# the Phase 1-3 logs' programs and gen.c's streams; the AArch64 library
	# objects linked by the system's C compiler (docs/export.md §10).
	run fmt:decoder sh "$root/test/fmt/decoder/run.sh" "$OUT/gyr" "$root"
	# std.fmt.ryu against 10 000 doubles and 10 000 floats, and fmt.sink.print
	# to stdout, natively on each AArch64 host that runs here (docs/fmt.md §11.4).
	run fmt:ryu sh "$root/test/fmt/ryu/run.sh" "$OUT/gyr" "$root"
	# Long SIMD scans and bitmap containers that need a host-sized stack.
	run gyr_test:scans "$OUT/gyr" test --host native "$root/test/str/scan.gyr" "$root/test/collections/roaring.gyr"
	# std.str's tests natively (in the simulator they run with gyr test std),
	# and the AArch64 library object linked by the system's C compiler.
	run str:host sh "$root/test/str/host.sh" "$OUT/gyr" "$root"
	# std.encoding's tests natively, 10 000 decimals against this libc's
	# strtod, as_f64 and the writers' float (docs/encoding.md §7).
	run encoding:host sh "$root/test/encoding/run.sh" "$OUT/gyr" "$root"
	run export:host sh "$root/test/export/host.sh" "$OUT/gyr" "$root"
	# Shared libraries both ways (docs/host.md §19, docs/export.md §11): libm's
	# hypot and zlib's crc32 imported, natively and in GYR_CONTAINER_DYNAMIC;
	# the CRC as a .dylib and a .so called from C and Python's ctypes (in
	# GYR_CONTAINER_PYTHON for Linux), a library's lazy data stack; each
	# half skipped with a line where it cannot run.
	run hw:host sh "$root/test/hw/host/run.sh" "$OUT/gyr" "$root"
	# The bundled C preprocessor and declaration parser (docs/cparse.md §9): its
	# golden headers (test/cparse/**/*.h, at least 80) and the vendor headers,
	# ESP-IDF's for the ESP32-C3 and the pico-sdk's hardware/*.h, skipped lists golden.
	run cparse sh "$root/test/cparse/run.sh" "$OUT/gyr" "$root"
	# and its interface, src/cparse.h: literals against C11 6.4.4, the ABIs, the table.
	run unit:cparse "$OUT/test_cparse" "$root/test/cparse"
	# gyr bindgen (docs/bindgen.md §7): esp_err.h and hardware/gpio.h as golden
	# modules, formatted and type-checked; the cases, the committed form in the
	# simulator, use c.NAME's [[header]] entries and --locked's refusal.
	run bindgen sh "$root/test/bindgen/run.sh" "$OUT/gyr" "$root"
	# The Vulkan engine's SPIR-V (docs/gpu.md §8): each stage of the five
	# test shaders (test/spirv/*.gyr, golden) as test/spirv/fixture.sh had
	# spirv-val validate it, by its words and checksum.
	run spirv sh "$root/test/spirv/run.sh" "$OUT/gyr" "$root"
	# The Metal engine's MSL (docs/gpu.md §10.7): the five test shaders'
	# sources (test/msl/*.gyr, golden) as test/msl/fixture.sh had the OS's
	# Metal compiler accept them, by their bytes and checksum.
	run msl sh "$root/test/msl/run.sh" "$OUT/gyr" "$root"
	# The GPU pipeline at run time, off the screen (docs/gpu.md §10.9): Lane
	# Gyr on cpu_lanes (each host that runs here), msl and spirv (a Mac)
	# held to the CPU-lanes engine's lines; draws into textures and Metal's
	# window path with a layer in no window, on the Mac's GPU.
	run gpu sh "$root/test/gpu/run.sh" "$OUT/gyr" "$root"
	run gyr_test:gpu "$OUT/gyr" test "$root/lib/gpu_inspector/tests"
	# lib/gfx, the 2D and text layer outside std (docs/stdlib.md): its
	# #[test]s natively (font parsing, the fuzzing of truncated and
	# corrupted fonts, the rasteriser, the atlas; system fonts where the
	# machine has them), glyph coverage as text against its golden on each
	# host that runs here, and the renderer through std.gpu's frame capture
	# against a reference image on msl and spirv (a Mac).
	run gyr_test:gfx "$OUT/gyr" test --until 60s "$root/lib/gfx/tests"
	run gfx sh "$root/test/gfx/run.sh" "$OUT/gyr" "$root"
	# lib/canvas, the shader-in-a-window layer outside std: its #[test]s
	# natively (a frame's input and clock, no window and no GPU), its three
	# examples type-checked, and a headless canvas's frame, uniforms and blit
	# against a golden on msl and spirv (a Mac).
	run gyr_test:canvas "$OUT/gyr" test "$root/lib/canvas/tests"
	run canvas sh "$root/test/canvas/run.sh" "$OUT/gyr" "$root"
	# The large example projects with gyr build --release (docs/toolchain.md).
	run release sh "$root/test/release/run.sh" "$OUT/gyr" "$root"
	# Sandboxed WebAssembly execution and validation, with no external engine.
	run wasm sh "$root/test/wasm/run.sh" "$OUT/gyr" "$root"
	# Direct Wasm code generation and embedding, including a Gyr VM round trip.
	run wasm_backend sh "$root/test/wasm_backend/run.sh" "$OUT/gyr" "$root"
	run gyr_test:wasm "$OUT/gyr" test --locked --until 60s "$root/lib/wasm"
	# lib/lua, pure Gyr Lua 5.5 interpreter outside std: its #[test]s and
	# adapted Lua.org scripts run through examples/lua_cli.
	run gyr_test:lua "$OUT/gyr" test "$root/lib/lua/tests"
	run lua sh "$root/test/lua/run.sh" "$OUT/gyr" "$root"
	# lib/game, the Raylib-style game layer outside std (docs/stdlib.md):
	# its #[test]s natively (a frame's input, its clock and fixed
	# timestep, the 2D camera's transform, none of which needs a window
	# or a GPU), its example type-checked, and a game with no window's
	# frame, camera, render texture and input held to a golden on msl and
	# spirv (a Mac).
	run gyr_test:img "$OUT/gyr" test "$root/lib/img/tests"
	run gyr_test:jxl:img "$OUT/gyr" test "$root/lib/img/jxl/tests"
	run gyr_test:jxl_metadata:img "$OUT/gyr" test "$root/lib/img/jxl/metadata/tests"
	run gyr_test:jxl_blocks:img "$OUT/gyr" test "$root/lib/img/jxl/blocks/tests"
	run gyr_test:jxl_butteraugli:img "$OUT/gyr" test "$root/lib/img/jxl/butteraugli/tests"
	run gyr_test:jxl_encoder:img "$OUT/gyr" test "$root/lib/img/jxl/encoder/tests"
	run gyr_test:jxl_transcode:img "$OUT/gyr" test "$root/lib/img/jxl/transcode/tests"
	run gyr_test:audio "$OUT/gyr" test "$root/lib/audio/tests"
	run gyr_test:game "$OUT/gyr" test "$root/lib/game/tests"
	run game sh "$root/test/game/run.sh" "$OUT/gyr" "$root"
	# lib/gui, the GUI layer outside std (docs/stdlib.md): its #[test]s
	# natively (the boxes of a frame and the rectangles pass 1 resolves
	# them to, the state table and the ids that key it, the widgets
	# against fed events, none of which needs a window or a GPU), its two
	# examples type-checked, and a frame of the starter widgets drawn by a
	# renderer with no window held to a golden on msl and spirv (a Mac).
	run gyr_test:gui "$OUT/gyr" test "$root/lib/gui/tests"
	run gui sh "$root/test/gui/run.sh" "$OUT/gyr" "$root"
	# Archive codecs and two-way interoperability with Python.
	run gyr_test:archive "$OUT/gyr" test --locked "$root/lib/archive/tests"
	run archive sh "$root/test/archive/run.sh" "$OUT/gyr" "$root"
	# WAL replay, corruption detection and torn-tail recovery.
	run gyr_test:wal "$OUT/gyr" test "$root/lib/wal/tests"
	run gyr_test:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/tests"
	run gyr_test:sql:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/sql/tests"
	run gyr_test:compat:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/compat/tests"
	run gyr_test:scalar:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/scalar/tests"
	run gyr_test:attach:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/attach/tests"
	run gyr_test:analytics:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/analytics/tests"
	run gyr_test:fts:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/fts/tests"
	run gyr_test:virtual:sqlite "$OUT/gyr" test --locked "$root/lib/sqlite/virtual/tests"
	run sqlite sh "$root/test/sqlite/run.sh" "$OUT/gyr" "$root"
	run gyr_test:raft "$OUT/gyr" test --locked "$root/lib/raft/tests"
	run stress:raft "$OUT/gyr" run --locked "$root/bench/raft" -- 32 1024 1 1
	posix "requires directory sync and POSIX process control" raft sh "$root/test/raft/run.sh" "$OUT/gyr" "$root"
	run gyr_test:search "$OUT/gyr" test --locked "$root/lib/search/tests"
	run gyr_test:pdf "$OUT/gyr" test --locked "$root/lib/pdf/tests"
	run layout:pdf "$OUT/gyr" test --locked "$root/lib/pdf/layout/tests"
	run invoice:pdf "$OUT/gyr" check --locked "$root/examples/invoice"
	run unicode:pdf "$OUT/gyr" check --locked "$root/examples/pdf_unicode"
	run variations:pdf "$OUT/gyr" check --locked "$root/examples/pdf_variations"
	# Database protocol fixtures and private servers when installed.
	run gyr_test:mysql "$OUT/gyr" test --locked "$root/lib/mysql/tests"
	run bench:mysql "$OUT/gyr" run --locked "$root/bench/mysql"
	posix "uses mariadbd or mysqld" mysql sh "$root/test/mysql/run.sh" "$OUT/gyr" "$root"
	run gyr_test:postgres "$OUT/gyr" test --locked "$root/lib/postgres/tests"
	posix "uses initdb and pg_ctl" postgres sh "$root/test/postgres/run.sh" "$OUT/gyr" "$root"
	run gyr_test:reticulum "$OUT/gyr" test --locked "$root/lib/reticulum/tests"
	run reticulum sh "$root/test/reticulum/run.sh" "$OUT/gyr" "$root"
	run quic sh "$root/lib/quic/tests/run.sh" "$OUT/gyr"
	run gyr_test:irc "$OUT/gyr" test --locked "$root/lib/irc/tests"
	run irc sh "$root/test/irc/run.sh" "$OUT/gyr" "$root"
	# Twitch fixtures, local TLS EventSub handoff and offline example smoke tests.
	run gyr_test:twitch "$OUT/gyr" test --locked "$root/lib/twitch/tests"
	run gyr_test:storage:twitch "$OUT/gyr" test --locked "$root/lib/twitch/storage_tests"
	run sachiko:twitch sh "$root/examples/sachiko/tests/run.sh" "$OUT/gyr" "$root"
	run twitch sh "$root/test/twitch/run.sh" "$OUT/gyr" "$root"
	# lib/mqtt, pure Gyr MQTT 3.1/3.1.1/5.0 library outside std: its #[test]s
	# natively (wire, properties, all 15 packets, wildcards/shared subs, QoS
	# 0/1/2 sessions, broker state machine, client over pipe) and live TCP
	# loopback + CLI integration tests for examples/mqtt_server and mqtt_client.
	run gyr_test:mqtt "$OUT/gyr" test "$root/lib/mqtt/tests"
	run mqtt sh "$root/test/mqtt/run.sh" "$OUT/gyr" "$root"
	# Discord protocol tests, local HTTPS/WSS/UDP peers and offline example CLIs.
	run gyr_test:discord "$OUT/gyr" test --locked "$root/lib/discord/tests"
	run dive:discord "$OUT/gyr" test --locked "$root/examples/discord_dive/tests"
	run moderation:discord "$OUT/gyr" test --locked "$root/examples/discord_moderation/tests"
	run tickets:discord "$OUT/gyr" test --locked "$root/examples/discord_tickets/tests"
	run music:discord "$OUT/gyr" test --locked "$root/examples/discord_music/tests"
	run discord sh "$root/test/discord/run.sh" "$OUT/gyr" "$root" peers
	run examples:discord sh "$root/test/discord/run.sh" "$OUT/gyr" "$root" examples
	# Cross-build desktop programs and optionally run native smoke tests.
	run desktop sh "$root/test/desktop/run.sh" "$OUT/gyr" "$root"
	# Android cross-compilation and APK tools. Real SDK and emulator tests opt in.
	run android:objects sh "$root/test/android/objects.sh" "$OUT/gyr" "$root"
	posix "builds APKs with POSIX tools" android:app sh "$root/test/android/run.sh" "$OUT/gyr" "$root"
	if [ "${GYR_ANDROID_SDK_TEST:-}" = 1 ] || [ "${GYR_ANDROID_SMOKE:-}" = 1 ]; then
		posix "needs the Android SDK and NDK" android:sdk sh "$root/test/android/sdk.sh" "$OUT/gyr" "$root"
	fi

	# Native iOS objects, UIKit callbacks and app tooling. Only the optional
	# simulator smoke test boots a device, created just for that run.
	run ios:objects sh "$root/test/ios/objects.sh" "$OUT/gyr" "$root"
	run ios:gfx sh "$root/test/ios/gfx.sh" "$OUT/gyr" "$root"
	posix "needs the host C ABI" ios:input sh "$root/test/ios/input.sh" "$OUT/gyr" "$root"
	posix "builds iOS apps with POSIX tools" ios:app sh "$root/test/ios/run.sh" "$OUT/gyr" "$root"
	# tools/macapp.sh: a macOS binary wrapped in a NAME.app bundle (its
	# Info.plist, executable, resources and ad-hoc signature); a Mac only.
	run macapp sh "$root/test/macapp/run.sh" "$OUT/gyr" "$root"
	# Host manifests (docs/host.md §8): gyr host list with and without a
	# program, --host names hyphenated and underscored, gyr cparse's 64-bit
	# C ABIs, and tools/syscall2gyr (built into $OUT by meson).
	run host sh "$root/test/host/run.sh" "$OUT/gyr" "$root" "$OUT"
	# gyr test on the AArch64 hosts against goldens (docs/tools.md §2.8),
	# natively, or linux-aarch64 in GYR_CONTAINER; skipped with a line where
	# neither runs.
	run host:test sh "$root/test/testing/host/run.sh" "$OUT/gyr" "$root"
	# The CPU-lanes engine (docs/shader.md §12): the particle step under
	# gyr test bit for bit against its scalar reference and Lane Gyr's
	# lowering on each host that runs here, the q<8,8> step on the RP2350.
	run shader:lanes sh "$root/test/shader/run.sh" "$OUT/gyr" "$root"
	# gyr bench on the AArch64 hosts against goldens (docs/tools.md §2.9),
	# with the fake counter: the rows, the noisy refusal, --diff, --json, a
	# program benched whole, the failures; skipped with a line where no host
	# runs.
	run host:bench sh "$root/test/bench/run.sh" "$OUT/gyr" "$root"
	# gyr prof's Done lines (docs/prof.md §7) on each source that runs here:
	# the line counter > 95 % in count_newlines, the HTTP server's serve
	# instances and wait call, two workers named, a run ended by --until,
	# raw lines read back; skipped with a line where a source cannot run.
	run prof sh "$root/test/prof/run.sh" "$OUT/gyr" "$root"
	# Goose's sixteen benchmarks ported to Gyr (bench/goose, task 71): each at
	# its small size, natively, its lines against Goose's; skipped with a line
	# on a machine that is no AArch64 host. The comparison with Goose itself
	# (bench/goose/results.md) is `sh bench/goose/run.sh GYR . compare`.
	run goose sh "$root/bench/goose/run.sh" "$OUT/gyr" "$root"
	# std's CRC32, ChaCha20 and SHA-256 kernels at 1 MB against their lines (bench/kernels, task 77; timing: `run.sh GYR . compare`).
	run kernels sh "$root/bench/kernels/run.sh" "$OUT/gyr" "$root"
	# The host speed gates' own programs (bench/host/speed, task 87) at their small size against
	# their lines and their C and C++ fixtures; the table (bench/host/results.md) is `run.sh GYR . compare`.
	run hostspeed sh "$root/bench/host/run.sh" "$OUT/gyr" "$root"
	# The root checks and guard pages without a simulator (docs/host.md §13.4):
	# a reference kept across a pop, one past its array's scope, a recursion
	# with no end and a C call with a lying #[stack_bound], against goldens.
	run host:roots sh "$root/test/host/roots/run.sh" "$OUT/gyr" "$root"
	# A trap's place (docs/host.md §10.3): gyr run names an overflow's, an
	# index's and an assert's FILE:LINE:COL; the image run as it is writes
	# the offset of its call of __gyr_trap from .text.
	run host:site sh "$root/test/host/site/run.sh" "$OUT/gyr" "$root"
	# Data stacks in reserved address space (docs/host.md §13.1, task 73): a
	# stack grown to 100 MiB resident as that and no more, growth past a
	# reservation trapped naming the stack, gyr test's high-water mark in gyr
	# size --stacks; and every program of test/stacks natively, plain and
	# under --check-roots.
	run host:reserve sh "$root/test/host/reserve/run.sh" "$OUT/gyr" "$root"
	run stacks:host sh "$root/test/stacks/host.sh" "$OUT/gyr" "$root"
	# gyr run --watch (docs/host.md §10.2): an edited copy built and run again.
	run host:watch sh "$root/test/host/watch.sh" "$OUT/gyr" "$root"
	# std.os and the host's executor (docs/os.md §11, docs/exec.md §16) on
	# each AArch64 host: TCP and UDP on the executor, an idle second asleep in
	# the wake source, files, maps, directories, a pipe through a child,
	# signals through #[isr(SIG)], the Phase 3 web server on std.net's host
	# implementation, std.os's tests.
	run os sh "$root/test/os/run.sh" "$OUT/gyr" "$root"
	# Authenticated local files and per-user credential storage. Live changes
	# to a disposable keychain account require GYR_TEST_KEYCHAIN=1.
	run os:keychain sh "$root/test/os/keychain.sh" "$OUT/gyr" "$root"
	run gyr_test:storage "$OUT/gyr" test "$root/test/crypto/storage"
	# RSA key generation and decryption, which exist on hosts only. OpenSSL
	# interoperability is in test/tls/run.sh.
	run gyr_test:rsa "$OUT/gyr" test --until 30s "$root/test/crypto/rsa"
	run os:dx sh "$root/test/os/dx/run.sh" "$OUT/gyr" "$root"
	# gyr new (docs/toolchain.md): a project made, run, refused over, built for devices.
	run new sh "$root/test/new/run.sh" "$OUT/gyr" "$root"
	# gyr doc: standalone HTML, Markdown and project discovery.
	run doc sh "$root/test/doc/run.sh" "$OUT/gyr"
	run library sh "$root/test/library.sh" "$OUT/gyr" "$root"
	# No user-visible string in src/ or tools/ cites a missing docs/*.md.
	run docrefs sh "$root/test/docrefs.sh"
	# Windows on x86-64 (docs/windows.md §8): hello's size and its PE read
	# back, the stack probe; with GYR_WINDOWS, runs on the Windows machine
	# and the echo server under IOCP (each skipped with a line without it).
	run windows sh "$root/test/windows/run.sh" "$OUT/gyr" "$root"
	run windows:echo sh "$root/test/windows/echo.sh" "$OUT/gyr" "$root"
	# std.tls (docs/tls.md §9, §10): the public-key primitives against their
	# standards and server and client over a pipe, on each host that runs
	# here; the credentials files made again; the Phase 3 web server with
	# tls serving curl; the client against openssl s_server; five seconds
	# of the record layer's fuzz; the RAM per connection on the C3 (<= 24 KB)
	# and the host.
	run tls sh "$root/test/tls/run.sh" "$OUT/gyr" "$root"
	# Task 75's Done lines (docs/os.md §3.5): an echo server with 10 000
	# connections from netclient.c's socket mode on io_uring, on epoll and
	# on kqueue (≤ 32 KB of code, ≤ 4 MB resident, 0 % CPU idle), the
	# ring probed first and a failure when it is refused; skipped with a
	# line where a host cannot run.
	posix "netclient is a POSIX program, and the legs are Linux and macOS" uring sh "$root/test/uring/run.sh" "$OUT/gyr" "$root"
	# #[thread] workers and typed queues (docs/threads.md §10) on each
	# AArch64 host, plain and --check-roots: spawn and join, a supervisor's
	# restarts, thread.blocking, a thread's own executor and data stacks,
	# the guard and a plain thread's trap, Goose's threaded Mandelbrot.
	run threads sh "$root/test/threads/run.sh" "$OUT/gyr" "$root"
	# hal.linux, the hosted HAL (docs/hal_linux.md §6): its ioctl numbers
	# and layouts against the kernel's headers, a tty over a pty pair; and,
	# on a Linux machine that loads modules (the podman machine's VM),
	# gpio-sim's lines through sysfs and the AHT20 driver on i2c-stub;
	# skipped with a line where there is none.
	run hal_linux sh "$root/test/hal_linux/run.sh" "$OUT/gyr" "$root"
	# std.simd and #[dispatch] (docs/simd.md §11): test/simd/lanes.gyr and the
	# line counter's kernel natively on an AArch64 host, the x86-64 line
	# counter's size and three bodies, and with GYR_CONTAINER_AMD64 the
	# x86-64 bodies run.
	run simd sh "$root/test/simd/run.sh" "$OUT/gyr" "$root"
	# The Phase 1-3 corpus natively on the AArch64 hosts (docs/host.md §12):
	# the programs, the simulator cases' part-independent expectations and
	# gyr test on std's test directories, exclusions by reason; every run
	# made again under --check-roots (the write hook's replacement, §13),
	# which must end alike.
	run host_corpus env CHECK_ROOTS=1 sh "$root/test/host_corpus.sh" "$OUT/gyr" "$root"
	# the cache end to end (docs/cache.md §9): a sample cold, warm and
	# without it, byte for byte; poisoning; stale keys; a root error
	run cache sh "$root/test/cache/run.sh" "$OUT/gyr" "$root"
fi

# A name that selects no group is a path when there is one of that name
# (./test/run.sh bench), else a typo, not an empty run.
if [ -s "$q/select" ]; then
	while IFS= read -r w; do
		[ "$w" = golden ] && continue
		found=
		while IFS= read -r m; do
			case $m in "$w" | "$w":* | *:"$w") found=1 ;; esac
		done <"$q/matched"
		[ -n "$found" ] && continue
		[ -e "$w" ] || { echo "run.sh: $w: no group or path of that name" >&2; exit 2; }
		printf '%s\n' "$w" >>"$q/paths"
	done <"$q/select"
fi

# The golden runner prints one line per failure (or update) and a summary:
# on the paths given, or on every case when it is selected (by no
# arguments at all, or by name).
if [ -s "$q/paths" ]; then
	set --
	while IFS= read -r p; do
		set -- "$@" "$p"
	done <"$q/paths"
	njobs=$((njobs + 1))
	echo golden >"$q/$njobs.name"
	{
		printf 'exec '
		for a in sh "$root/test/golden.sh" --gyr "$OUT/gyr" --root "$root" "$@"; do
			quote "$a"
		done
		echo
	} >"$q/$njobs.sh"
else
	run golden sh "$root/test/golden.sh" --gyr "$OUT/gyr" --root "$root"
fi

# Claimed first: the groups that take longest (in the DEBUG=1 build), so
# that none of them starts last; then the rest in this file's order. Each
# with its weight, about its seconds in a DEBUG=1 part on CI's 4-processor
# runner, that SHARD deals by (the rest weigh 30 each); keep it slowest
# first, and refresh it from the parts' "run.sh: slowest" lines when a
# part runs much longer than the others.
first="golden 0
gyr_test:std_rp2350 4250
rp2350:riscv 4000
rv_corpus:c3 3500
esp:wake 3200
rp2350 3150
gyr_test:std 3050
thumb_corpus 2550
thumb_corpus:rp2350 1650
gyr_test:std_rp2040 1550
rv_corpus:noa 1200
ir_corpus 1200
hw:pico 1100
rv_corpus:e 1100
tls 1050
rv_corpus:full 1000
sim_corpus 950
gyr_test:std_nrf52840 800
net 800
host_corpus 700
hw 700
release 550
drivers:ws2812 450
net:host 400
desktop 300
flash:esp 300
wasm 300
wifi:http 250
http:corpus_rp2350 200
sqlite 200
esp:lp 150
fmt:decoder 100"
i=1
while [ "$i" -le "$njobs" ]; do
	echo "$i $(cat "$q/$i.name")"
	i=$((i + 1))
done >"$q/names"
# Run alone, after every other job: the groups that hold wall-clock times
# to a fraction of a second (hw:selftest's fake board reboots on a 5x
# scaled schedule, each test's time checked to 0.2 s), which a loaded
# machine misses, and those that take the machine's sockets for
# themselves (uring's 10 000 connections at once, reset when the other
# network groups share the listen queue and the ports).
# The cache test compares the tree's .gyr directories before and after.
# Wait for host tests to finish writing their .gyr/stacks measurements.
alone="hw:selftest uring cache"
# The Pico dry run times a pseudo-terminal echo to within 5 ms.
# Give it a quiet machine on the macOS runner.
if [ "$(uname -s)" = Darwin ]; then
	alone="$alone hw:pico"
fi
# Keep the large Wasm and Lua arenas from competing on Windows.
if [ -n "$win" ]; then
	alone="$alone gyr_test:wasm gyr_test:lua lua"
fi
for f in $alone; do
	awk -v f="$f" '$2 == f { print $1 }' "$q/names"
done >"$q/alone"
printf '%s\n' "$first" >"$q/weights"
# A platform can move a weighted group into the serial queue.
awk 'FILENAME == ARGV[1] { serial[$1] = 1; next }
	FILENAME == ARGV[2] { w[$1] = $2; o[++n] = $1; next }
	!($1 in serial) { id[$2] = $1 }
	END { for (i = 1; i <= n; i++) if (o[i] in id) print id[o[i]], w[o[i]] }' \
	"$q/alone" "$q/weights" "$q/names" >"$q/first"
awk '{ print $1 }' "$q/first" >"$q/order"
# (FILENAME, not NR == FNR: either list may be empty when names select
# the groups.)
awk -v a="$q/order" -v b="$q/alone" 'FILENAME == a || FILENAME == b { skip[$1] = 1; next }
	!($1 in skip) { print $1 }' "$q/order" "$q/alone" "$q/names" >"$q/rest"
cat "$q/rest" >>"$q/order"
# SHARD=K/N: the order (slowest first) dealt by weight, each job to the
# part with the least weight so far (round-robin dealing put the 2nd, 6th,
# 10th and 14th slowest in one part, which ran twice as long as the
# others and past CI's timeout); the alone jobs every N-th from the K-th;
# golden in every part, as it deals its own cases out. The others are
# marked skipped: no worker claims them, none prints.
if [ "$shard_n" -gt 1 ]; then
	g=$(awk '$2 == "golden" { print $1 }' "$q/names")
	awk -v g="$g" -v k="$shard_k" -v n="$shard_n" -v d="$q" '
		FILENAME == ARGV[1] { w[$1] = $2; next }
		$1 == g { print; next }
		{
			b = 1
			for (i = 2; i <= n; i++) if (load[i] < load[b]) b = i
			load[b] += ($1 in w) ? w[$1] : 30
			if (b == k) print; else print "" > (d "/" $1 ".skip")
		}' "$q/first" "$q/order" >"$q/order.shard"
	mv "$q/order.shard" "$q/order"
	awk -v k="$shard_k" -v n="$shard_n" -v d="$q" '
		{ if (m++ % n == k - 1) print; else print "" > (d "/" $1 ".skip") }' \
		"$q/alone" >"$q/alone.shard"
	mv "$q/alone.shard" "$q/alone"
	for f in "$q"/*.skip; do
		[ -f "$f" ] && echo 0 >"${f%.skip}.rc"
	done
fi

job() {
	name=$(cat "$q/$1.name")
	t0=$(date +%s)
	sh "$q/$1.sh" >"$OUT/$name.log" 2>&1 </dev/null &
	echo $! >"$q/$1.pid"
	wait $!
	rc=$?
	rm -f "$q/$1.pid"
	echo "$(($(date +%s) - t0)) $name" >"$q/$1.secs"
	echo "$rc" >"$q/$1.rc"
}

worker() {
	while read -r n; do
		mkdir "$q/$n.claim" 2>/dev/null && job "$n"
	done <"$q/order"
}

# The alone jobs, one after another once every other job is done.
alone_worker() {
	while read -r n; do
		while [ ! -f "$q/$n.rc" ]; do
			sleep 1
		done
	done <"$q/order"
	while read -r n; do
		job "$n"
	done <"$q/alone"
}

k=0
while [ "$k" -lt "$JOBS" ]; do
	worker &
	pids="$pids $!"
	k=$((k + 1))
done
alone_worker &
pids="$pids $!"

# The results in this file's order, each as soon as it and those before it
# are done.
fail=0
pass=0
i=1
while [ "$i" -le "$njobs" ]; do
	while [ ! -f "$q/$i.rc" ]; do
		sleep 1
	done
	name=$(cat "$q/$i.name")
	if [ -f "$q/$i.skip" ]; then
		:
	elif [ -f "$q/$i.why" ]; then
		echo "skip  $name: $(cat "$q/$i.why")"
	elif [ "$(cat "$q/$i.rc")" = 0 ]; then
		pass=$((pass + 1))
		if [ "$name" = golden ]; then
			echo "ok    golden: $(tail -n 1 "$OUT/golden.log")"
			grep '^UPDATED' "$OUT/golden.log" | sed 's/^/      /'
		else
			echo "ok    $name"
		fi
	else
		fail=$((fail + 1))
		echo "FAIL  $name"
		sed 's/^/      /' "$OUT/$name.log"
	fi
	i=$((i + 1))
done
wait $pids 2>/dev/null
pids=

# the slowest groups, to keep the order above and the shards balanced
cat "$q"/*.secs 2>/dev/null | sort -rn | head -n 10 |
	awk '{ s = s (NR > 1 ? ", " : "") $2 " " $1 "s" } END { if (s != "") print "run.sh: slowest: " s }'
echo "run.sh: $pass passed, $fail failed${SHARD:+ (part $SHARD)}"
[ "$fail" -eq 0 ]
