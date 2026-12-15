#!/bin/sh
# The blob OS layer's link and its C half (docs/blob_osi.md §8):
#
#   unresolved_*   the unresolved-symbol list of Espressif's C3 controller
#                  as it shrinks: its archives alone (nearly every symbol
#                  of it the mask ROM's), with the ROM's symbol files
#                  (4: what libphy.a wants of an OS), with the layer's C
#                  half (the 24 gyr_osi_* callbacks the Gyr side writes);
#                  the Gyr side itself takes it to none (the golden case
#                  test/blob_osi/link/main.gyr)
#   blob           the controller's bytes as linked: the inputs with their
#                  hashes and the three regions
#   harness        libesp_osi.a behind test/blob_osi/c/harness.o on the
#                  RV32 simulator: a blob thread's stack switch both ways,
#                  a semaphore and a queue across it, malloc in the heap,
#                  the interrupt slots, the critical sections, sprintf
#   sym_*          symbol files (docs/link.md §11): an assignment and a
#                  PROVIDE against an archive's definition, aliases, the
#                  heap's symbols in the map, and the refusals
#   rom_missing    a program that calls the mask ROM (test/blob_osi/sim/)
#                  refused by gyr sim when the ROM's file is not there:
#                  a --std with no vendor/ beside it (docs/sim_esp.md §14)
#
#   sh test/blob_osi/run.sh build/gyr .        (UPDATE=1 rewrites expected/)
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyrosi.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
E=$root/test/blob_osi/expected
golden() {   # name, command…: run from the tree's root
	n=$1
	shift
	set +e
	(cd "$root" && "$@") >"$tmp/out" 2>"$tmp/err"
	rc=$?
	set -e
	{
		cat "$tmp/out"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			sed "s#$tmp/##g" "$tmp/err"
		fi
		echo "--- exit $rc"
	} >"$tmp/$n.txt"
	if [ "${UPDATE:-}" = 1 ]; then
		cp "$tmp/$n.txt" "$E/$n.txt"
		echo "UPDATED $n"
	elif cmp -s "$tmp/$n.txt" "$E/$n.txt"; then
		echo "ok    $n"
	else
		echo "FAIL  $n" >&2
		diff "$E/$n.txt" "$tmp/$n.txt" >&2 || true
		fail=1
	fi
}
V=vendor/esp32c3
OSI=std/hal/arch/riscv/esp_osi/c/libesp_osi.a
ARCH="$V/libbtdm_app.a $V/libphy.a $V/libbtbb.a"
ROM="--symbols $V/rom/esp32c3.rom.ld --symbols $V/rom/esp32c3.rom.bt_funcs.ld --symbols $V/rom/esp32c3.rom.eco3.ld --symbols $V/rom/esp32c3.rom.eco3_bt_funcs.ld --symbols $V/rom/esp32c3.rom.libgcc.ld --symbols $V/rom/esp32c3.rom.newlib.ld"
# what a Gyr program of the controller calls (drivers/ble, the layer)
WANT="--want btdm_osi_funcs_register --want btdm_controller_init --want btdm_controller_enable
--want btdm_controller_get_compile_version --want API_vhci_host_send_packet
--want API_vhci_host_register_callback --want API_vhci_host_check_send_available
--want register_chipv7_phy --want phy_wakeup_init --want bt_bb_v2_init_cmplx"
OSIWANT="--want esp_osi_register --want esp_osi_resume --want esp_osi_isr --want esp_osi_block
--want esp_osi_thread --want esp_osi_heap_size"
# shellcheck disable=SC2086
golden unresolved_archives "$gyr" link --isa rv32 $WANT $ARCH
# shellcheck disable=SC2086
golden unresolved_rom "$gyr" link --isa rv32 $WANT $ROM $ARCH
# shellcheck disable=SC2086
golden unresolved_osi "$gyr" link --isa rv32 $WANT $OSIWANT --heap 49152 $ROM $ARCH $OSI
# the 24 callbacks at made-up addresses: the regions of the whole blob
defs=""
for f in alloc free mask unmask sem_new sem_free sem_take sem_give queue_new queue_free \
	queue_item queue_slot queue_done task_new task_end intr_alloc intr_enable read_mac \
	srand rand lp_to_hus hus_to_lp; do
	defs="$defs --define gyr_osi_$f=0x42100000"
done
# shellcheck disable=SC2086
(cd "$root" && "$gyr" link --isa rv32 --flash 0x42000000 --data 0x3fc80000 --map $WANT $OSIWANT \
	$defs --heap 49152 $ROM $ARCH $OSI) >"$tmp/blob.map" 2>&1 || { cat "$tmp/blob.map" >&2; fail=1; }
sed -n '1,/^libbtdm_app/p' "$tmp/blob.map" | sed '$d' >"$tmp/blob.head"
golden blob cat "$tmp/blob.head"
# the C half on the RV32 simulator
C=test/blob_osi/c
(cd "$root" && "$gyr" link --isa rv32 --flash 0x10000000 --data 0x20000000 --heap 4096 \
	--want harness_main --want _start -o "$tmp/h.hex" $C/start.o $C/harness.o $OSI)
cat >"$tmp/h.sim" <<'SIM'
expect stop break
expect a0 0
expect a1 0x123456
SIM
if "$gyr" sim "$tmp/h.hex" --machine "$root/test/sim/rv32/hazard3.machine" "$tmp/h.sim" \
	>"$tmp/h.out" 2>&1; then
	echo "ok    harness: libesp_osi.a on the RV32 simulator, every check (trace 123456)"
else
	echo "FAIL  harness: libesp_osi.a on the RV32 simulator" >&2
	cat "$tmp/h.out" >&2
	fail=1
fi
# symbol files
S=test/blob_osi/sym
L=test/link/fixtures/rv32imc/libcrc.a
AT="--flash 0x10002000 --data 0x20001000 --bss 0x20002000"
# shellcheck disable=SC2086
golden sym_assign "$gyr" link --isa rv32 $AT --want crc32 --map --symbols $S/assign.ld $L
# shellcheck disable=SC2086
golden sym_provide "$gyr" link --isa rv32 $AT --want crc32 --want only_here --map --symbols $S/provide.ld $L
# shellcheck disable=SC2086
golden sym_alias "$gyr" link --isa rv32 $AT --want crc32 --want rom_crc --heap 64 --map --symbols $S/alias.ld $L
golden sym_dangling "$gyr" link --isa rv32 --want crc32 --want dangling --symbols $S/alias.ld $L
golden sym_bad "$gyr" link --isa rv32 --want crc32 --symbols $S/bad.ld $L
golden sym_open "$gyr" link --isa rv32 --want crc32 --symbols $S/open.ld $L
golden sym_big "$gyr" link --isa rv32 --want crc32 --symbols $S/big.ld $L
golden sym_missing "$gyr" link --isa rv32 --want crc32 --symbols $S/none.ld $L
golden heap_taken "$gyr" link --isa rv32 --want crc32 --heap 64 --define gyr_blob_heap=0x100 $L
# the mask ROM the simulator loads (docs/sim_esp.md §14): not found
mkdir "$tmp/std"
# (a copy where links cannot be made: Windows without the privilege)
for e in "$root"/std/*; do ln -s "$e" "$tmp/std/" 2>/dev/null || cp -RL "$e" "$tmp/std/"; done
golden rom_missing "$gyr" sim --std "$tmp/std" --until 1ms test/blob_osi/sim/main.gyr
exit $fail
