#!/bin/sh
# The size comparison of docs/avr.md §13 and the Phase 1 size gate: five
# small programs in Gyr (bench/*.gyr) and in C (bench/c/*.c), flash bytes
# of each, against the committed table bench/sizes.txt.
#
#   bench/size.sh            measure and compare with the table
#   UPDATE=1 bench/size.sh   rewrite the table with the measured sizes
#
# The Gyr column is `gyr size --target attiny85` (the image: vectors,
# startup, code and flash data). The C column is avr-gcc -Os
# -mmcu=attiny85 -DF_CPU=1000000UL, .text plus .data; it is measured only
# when avr-gcc is there (AVR_GCC, else avr-gcc on the PATH, else
# /opt/homebrew/opt/avr-gcc@14/bin/avr-gcc; AVR_OBJCOPY, else avr-objcopy)
# and otherwise kept from the table.
#
# Fails (exit 1) when blink is over 120 bytes (the Phase 1 gate, doc.pdf:
# "Gyr compiles a blinking LED to under 120 bytes"), when a program is
# more than 10 % larger than its avr-gcc -Os equivalent (task 16), or when
# a Gyr row is larger than the table says without the table being
# updated. A row that shrank is reported and passes; UPDATE=1 records it.
# Without avr-gcc the C column comes from the table, so the script runs
# (and CI runs it) anywhere.
#
# The Cortex-M columns (Phase 2, task 25): the same five programs for the
# RP2040 (bench/rp2040/*.gyr, `gyr size --target rp2040`: the image from
# CORTEX.vectors, its vector table, startup, clock_init and code: the
# image's flash less its `__boot2` row, the 256 bytes of the second stage
# the part image carries in front, docs/thumb.md §2, which the C side's
# rp2040.ld leaves out the same way) against bare-metal C (bench/c/rp2040/*.c, no pico-sdk: the
# same clock sequence and vector table, bench/c/rp2040/rp2040.h) built with
# arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -ffreestanding
# -nostdlib and bench/c/rp2040/rp2040.ld, the bytes of the binary (ARM_GCC,
# else arm-none-eabi-gcc on the PATH; ARM_OBJCOPY, else arm-none-eabi-objcopy
# beside it); without it the column comes from the table. Fails when a
# program is larger than its arm-none-eabi-gcc -Os equivalent (the
# threshold where task 25 left it: every ratio at most 1.00), or grows.
#
# The RP2350's columns (task 27): bench/rp2350/PROG.gyr where it exists
# (uart, which names TIMER0), else bench/rp2040/PROG.gyr, with `gyr size
# --target rp2350` (the whole image: vector table, IMAGE_DEF block,
# startup, clock_init, code), against bench/c/rp2350/*.c (the same bare
# metal for the RP2350: its clock sequence store for store, its vector
# table and IMAGE_DEF block) built with arm-none-eabi-gcc -mcpu=cortex-m33
# -mthumb -Os and bench/c/rp2350/rp2350.ld. Fails when a row grows, or
# when a program is larger than its arm-none-eabi-gcc -Os equivalent (the
# threshold where tasks 25/27's size work left it: every ratio at most
# 1.00, as the RP2040's).
#
# The Phase 2 gate (task 29, docs/hw.md §13): bench/sizes.md, written with
# the table by UPDATE=1, has the five programs' columns again and the
# gate's rows: the programs of the concept's table on the RP2040 and the
# RP2350, each against its line in bench/gates.txt. Fails when a gate
# program is over its line on the RP2350 or grows past bench/sizes.md.
#
# The RISC-V columns (Phase 3 task 48, docs/rv32.md): bench/rp2040's
# programs built for the RV32 test parts (docs/manifest.md §24.4: the
# RP2040's peripherals behind a RISC-V core) in four configurations, each
# against bench/c/rp2040/*.c built with riscv64-elf-gcc -Os -march=… and
# bench/c/rp2040/rv32.ld (RV_GCC, else riscv64-elf-gcc or
# riscv-none-elf-gcc on the PATH; RV_OBJCOPY beside it): rv32 the full
# part (RV32IMAC + Zba/Zbb/Zbs, compressed) against -march=
# rv32imac_zba_zbb_zbs; noc the same without compressed forms ([target]
# opt = "speed") against rv32ima_zba_zbb_zbs; nozb the part without Zb*
# (rv32noa, RV32IMC) against rv32imc; rv32e the E part against
# rv32ec_zicsr -mabi=ilp32e. Without the compiler the C columns come from
# the table. Fails when a Gyr row grows; the ratios are recorded with a
# one-line reason per row where Gyr is larger (the notes), not gated.
#
# The ESP32-C3's column (Phase 3 task 56): test/esp/sim's blink, echo,
# sensor (log_temp) and the three tasks with two ISRs, gyr size --target
# esp32c3 and the application image's bytes, into bench/sizes.md; fails
# when one grows without UPDATE=1.
#
# The hosts' hello (Phase 4, docs/host.md §10): bench/host/hello.gyr on each
# host with an image writer, gyr size's image and the file's bytes,
# against bench/gates.txt's host_elf (1 KB) and host_macho (20 KB) lines.
#
# The AArch64 and x86-64 columns (Phase 4 tasks 79 and 69, docs/host.md §10): the five
# programs ported to a host (bench/host/PROG.gyr: a pin is a byte on stdout
# or a sample read from stdin, no delays, a fixed number of steps, main's
# u8 the exit status), `gyr size --host linux-aarch64` (and linux-x86_64)'s text + rodata +
# data (the static ELF's bytes less its headers: _start and the program),
# against bench/c/host/PROG.c (the same, with bench/c/host/host.h's system
# calls and _start, no libc) built with clang -Os --target=aarch64-linux-gnu (x86_64-linux-gnu)
# -ffreestanding -nostdlib, linked by ld.lld, .text + .rodata + .data
# (HOST_CLANG, else Homebrew's clang (llvm@22, llvm), else clang on the PATH;
# HOST_LLD, else Homebrew's ld.lld (lld@22, lld), else ld.lld on the PATH;
# HOST_SIZE, else llvm-size beside the clang or on the PATH). Without them
# the C column comes from the table. Fails when a Gyr row grows; the ratio
# is recorded, not gated (the plan sets no line for it).
#
# env: GYR  the gyr binary (default: built into build-bench/ by meson)

set -u
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root" || exit 2
table=bench/sizes.txt
update=${UPDATE:-0}

if [ -z "${GYR:-}" ]; then
	. "$root/test/meson.sh"
	meson_build "$root/build-bench" || { echo "size.sh: build failed" >&2; exit 2; }
	GYR=$root/build-bench/gyr
fi

gcc=${AVR_GCC:-}
if [ -z "$gcc" ]; then
	gcc=$(command -v avr-gcc 2>/dev/null || true)
	[ -n "$gcc" ] || gcc=/opt/homebrew/opt/avr-gcc@14/bin/avr-gcc
fi
[ -x "$gcc" ] || gcc=
objcopy=${AVR_OBJCOPY:-$(command -v avr-objcopy 2>/dev/null || true)}
if [ -n "$gcc" ] && [ -z "$objcopy" ] && [ -x "$(dirname "$gcc")/avr-objcopy" ]; then
	objcopy=$(dirname "$gcc")/avr-objcopy
fi
[ -n "$objcopy" ] || gcc=
agcc=${ARM_GCC:-$(command -v arm-none-eabi-gcc 2>/dev/null || true)}
aobjcopy=${ARM_OBJCOPY:-}
if [ -n "$agcc" ] && [ -z "$aobjcopy" ]; then
	aobjcopy=$(command -v arm-none-eabi-objcopy 2>/dev/null || true)
	if [ -z "$aobjcopy" ] && [ -x "$(dirname "$agcc")/arm-none-eabi-objcopy" ]; then
		aobjcopy=$(dirname "$agcc")/arm-none-eabi-objcopy
	fi
fi
[ -n "$aobjcopy" ] || agcc=
rgcc=${RV_GCC:-$(command -v riscv64-elf-gcc 2>/dev/null || command -v riscv-none-elf-gcc 2>/dev/null || true)}
robjcopy=${RV_OBJCOPY:-}
if [ -n "$rgcc" ] && [ -z "$robjcopy" ]; then
	robjcopy=$(echo "$rgcc" | sed 's/gcc$/objcopy/')
	[ -x "$robjcopy" ] || robjcopy=$(command -v "$(basename "$robjcopy")" 2>/dev/null || true)
fi
[ -n "$robjcopy" ] || rgcc=
hclang=${HOST_CLANG:-}
if [ -z "$hclang" ]; then
	for c in /opt/homebrew/opt/llvm@22/bin/clang /opt/homebrew/opt/llvm/bin/clang \
		"$(command -v clang 2>/dev/null || true)"; do
		if [ -n "$c" ] && [ -x "$c" ]; then
			hclang=$c
			break
		fi
	done
fi
hlld=${HOST_LLD:-}
if [ -z "$hlld" ]; then
	for c in /opt/homebrew/opt/lld@22/bin/ld.lld /opt/homebrew/opt/lld/bin/ld.lld \
		"$(command -v ld.lld 2>/dev/null || true)"; do
		if [ -n "$c" ] && [ -x "$c" ]; then
			hlld=$c
			break
		fi
	done
fi
hsize=${HOST_SIZE:-}
if [ -z "$hsize" ] && [ -n "$hclang" ] && [ -x "$(dirname "$hclang")/llvm-size" ]; then
	hsize=$(dirname "$hclang")/llvm-size
fi
[ -n "$hsize" ] || hsize=$(command -v llvm-size 2>/dev/null || true)
[ -n "$hlld" ] && [ -n "$hsize" ] || hclang=
tmp=$(mktemp -d "${TMPDIR:-/tmp}/bench.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

# old NAME COLUMN: the committed value (2 = Gyr, 3 = C), or empty.
old() {
	[ -f "$table" ] && awk -v n="$1" -v c="$2" '$1 == n { print $c }' "$table"
}

fail=0
: >"$tmp/rows"
for prog in blink counter uart checksum debounce; do
	gyr=$("$GYR" size --target attiny85 "bench/$prog.gyr" 2>"$tmp/err" |
		awk 'NR == 1 && $1 == "flash" { print $2 }')
	if [ -z "$gyr" ]; then
		echo "size.sh: gyr could not build bench/$prog.gyr:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	c=
	if [ -n "$gcc" ]; then
		"$gcc" -Os -mmcu=attiny85 -DF_CPU=1000000UL -o "$tmp/$prog.elf" "bench/c/$prog.c" &&
			"$objcopy" -O binary -j .text -j .data "$tmp/$prog.elf" "$tmp/$prog.bin" &&
			c=$(wc -c <"$tmp/$prog.bin" | tr -d ' ')
	fi
	[ -n "$c" ] || c=$(old "$prog" 3)
	[ -n "$c" ] || c=-
	was=$(old "$prog" 2)
	if [ "$c" = - ]; then ratio=-; else ratio=$(awk -v m="$gyr" -v c="$c" 'BEGIN { printf "%.2f", m / c }'); fi
	if [ -n "$was" ] && [ "$gyr" -gt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/$prog.gyr grew from $was to $gyr bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$was" ] && [ "$gyr" -lt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/$prog.gyr shrank from $was to $gyr bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/$prog.gyr has no row in $table; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	if [ "$prog" = blink ] && [ "$gyr" -gt 120 ]; then
		echo "size.sh: blink is $gyr bytes, over the 120-byte gate"
		fail=1
	fi
	if [ "$c" != - ] && [ $((gyr * 100)) -gt $((c * 110)) ]; then
		echo "size.sh: bench/$prog.gyr is $gyr bytes, more than 10 % over avr-gcc's $c"
		fail=1
	fi
	# the Cortex-M columns
	cm=$("$GYR" size --target rp2040 "bench/rp2040/$prog.gyr" 2>"$tmp/err" |
		awk 'NR == 1 && $1 == "flash" { f = $2 } $NF == "__boot2" { b = $1 } END { if (f != "") print f - b }')
	if [ -z "$cm" ]; then
		echo "size.sh: gyr could not build bench/rp2040/$prog.gyr:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	ac=
	if [ -n "$agcc" ]; then
		"$agcc" -mcpu=cortex-m0plus -mthumb -Os -ffreestanding -nostdlib -ffunction-sections \
			-fdata-sections -Wl,--gc-sections -Wl,-T,bench/c/rp2040/rp2040.ld \
			-o "$tmp/$prog.arm.elf" "bench/c/rp2040/$prog.c" &&
			"$aobjcopy" -O binary "$tmp/$prog.arm.elf" "$tmp/$prog.arm.bin" &&
			ac=$(wc -c <"$tmp/$prog.arm.bin" | tr -d ' ')
	fi
	[ -n "$ac" ] || ac=$(old "$prog" 6)
	[ -n "$ac" ] || ac=-
	cwas=$(old "$prog" 5)
	if [ "$ac" = - ]; then cratio=-; else cratio=$(awk -v m="$cm" -v c="$ac" 'BEGIN { printf "%.2f", m / c }'); fi
	printf '%-10s %6s %8s %6s %7s %8s %6s' "$prog" "$gyr" "$c" "$ratio" "$cm" "$ac" "$cratio" >>"$tmp/rows"
	if [ -n "$cwas" ] && [ "$cm" -gt "$cwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/rp2040/$prog.gyr grew from $cwas to $cm bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$cwas" ] && [ "$cm" -lt "$cwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/rp2040/$prog.gyr shrank from $cwas to $cm bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$cwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/rp2040/$prog.gyr has no row in $table; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	if [ "$ac" != - ] && [ "$cm" -gt "$ac" ]; then
		echo "size.sh: bench/rp2040/$prog.gyr is $cm bytes, more than arm-none-eabi-gcc's $ac"
		fail=1
	fi
	# the RP2350's columns: bench/rp2350/PROG.gyr where the program names
	# the part's registers, else bench/rp2040's built for the RP2350
	src=bench/rp2350/$prog.gyr
	[ -f "$src" ] || src=bench/rp2040/$prog.gyr
	m3=$("$GYR" size --target rp2350 "$src" 2>"$tmp/err" | awk 'NR == 1 && $1 == "flash" { print $2 }')
	if [ -z "$m3" ]; then
		echo "size.sh: gyr could not build $src for the rp2350:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	a3=
	if [ -n "$agcc" ]; then
		"$agcc" -mcpu=cortex-m33 -mthumb -Os -ffreestanding -nostdlib -ffunction-sections \
			-fdata-sections -Wl,--gc-sections -Wl,-T,bench/c/rp2350/rp2350.ld \
			-o "$tmp/$prog.m33.elf" "bench/c/rp2350/$prog.c" &&
			"$aobjcopy" -O binary "$tmp/$prog.m33.elf" "$tmp/$prog.m33.bin" &&
			a3=$(wc -c <"$tmp/$prog.m33.bin" | tr -d ' ')
	fi
	[ -n "$a3" ] || a3=$(old "$prog" 9)
	[ -n "$a3" ] || a3=-
	was3=$(old "$prog" 8)
	if [ "$a3" = - ]; then r3=-; else r3=$(awk -v m="$m3" -v c="$a3" 'BEGIN { printf "%.2f", m / c }'); fi
	printf ' %7s %8s %6s' "$m3" "$a3" "$r3" >>"$tmp/rows"
	# the RISC-V columns: COL is the table's column of Gyr's bytes, the C
	# column follows it
	col=11
	for cfg in rv32 noc nozb rv32e; do
		case $cfg in
		rv32) part=rv32full opt= march=rv32imac_zba_zbb_zbs abi=ilp32 top= ;;
		noc) part=rv32full opt=speed march=rv32ima_zba_zbb_zbs abi=ilp32 top= ;;
		nozb) part=rv32noa opt= march=rv32imc abi=ilp32 top= ;;
		rv32e) part=rv32e opt= march=rv32ec_zicsr abi=ilp32e top=-DSTACK_TOP=0x20000800 ;;
		esac
		mkdir -p "$tmp/$cfg"
		cp "bench/rp2040/$prog.gyr" "$tmp/$cfg/$prog.gyr"
		if [ -n "$opt" ]; then
			printf '[project]\nname = "bench"\n\n[target]\ndevice = "%s"\nopt = "%s"\n' "$part" "$opt" \
				>"$tmp/$cfg/gyr.toml"
		fi
		rm -f "$tmp/$cfg/$prog.bin"
		# shellcheck disable=SC2086
		rv=$("$GYR" size --target "$part" "$tmp/$cfg/$prog.gyr" 2>"$tmp/err" | awk 'NR == 1 && $1 == "flash" { print $2 }')
		if [ -z "$rv" ]; then
			echo "size.sh: gyr could not build bench/rp2040/$prog.gyr for the $part ($cfg):" >&2
			cat "$tmp/err" >&2
			exit 2
		fi
		rc=
		if [ -n "$rgcc" ]; then
			# shellcheck disable=SC2086
			"$rgcc" -march=$march -mabi=$abi $top -Os -ffreestanding -nostdlib -ffunction-sections \
				-fdata-sections -Wl,--gc-sections -Wl,-T,bench/c/rp2040/rv32.ld \
				-o "$tmp/$cfg/$prog.elf" "bench/c/rp2040/$prog.c" &&
				"$robjcopy" -O binary "$tmp/$cfg/$prog.elf" "$tmp/$cfg/$prog.bin" &&
				rc=$(wc -c <"$tmp/$cfg/$prog.bin" | tr -d ' ')
		fi
		[ -n "$rc" ] || rc=$(old "$prog" $((col + 1)))
		[ -n "$rc" ] || rc=-
		rwas=$(old "$prog" "$col")
		if [ "$rc" = - ]; then rr=-; else rr=$(awk -v m="$rv" -v c="$rc" 'BEGIN { printf "%.2f", m / c }'); fi
		printf ' %6s %6s %5s' "$rv" "$rc" "$rr" >>"$tmp/rows"
		if [ -n "$rwas" ] && [ "$rv" -gt "$rwas" ] && [ "$update" != 1 ]; then
			echo "size.sh: bench/rp2040/$prog.gyr for the $part ($cfg) grew from $rwas to $rv bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
			fail=1
		elif [ -n "$rwas" ] && [ "$rv" -lt "$rwas" ] && [ "$update" != 1 ]; then
			echo "size.sh: bench/rp2040/$prog.gyr for the $part ($cfg) shrank from $rwas to $rv bytes; UPDATE=1 bench/size.sh records it"
		elif [ -z "$rwas" ] && [ "$update" != 1 ]; then
			echo "size.sh: bench/rp2040/$prog.gyr has no $cfg row in $table; UPDATE=1 bench/size.sh adds it"
			fail=1
		fi
		col=$((col + 3))
	done
	# the AArch64 columns (task 79): the host port as a static ELF for Linux
	# on AArch64, text + rodata + data, against bench/c/host/PROG.c
	ha=$("$GYR" size --std "$root/std" --host linux-aarch64 "bench/host/$prog.gyr" 2>"$tmp/err" |
		awk '$1 == "text" && $3 == "rodata" { print $2 + $4 + $6 }')
	if [ -z "$ha" ]; then
		echo "size.sh: gyr could not build bench/host/$prog.gyr for linux-aarch64:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	hc=
	if [ -n "$hclang" ]; then
		"$hclang" --target=aarch64-linux-gnu -Os -ffreestanding -nostdlib -static -fno-stack-protector \
			-fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pic -fno-pie -ffunction-sections \
			-fdata-sections -fuse-ld=lld --ld-path="$hlld" -Wl,--gc-sections \
			-o "$tmp/$prog.a64.elf" "bench/c/host/$prog.c" 2>"$tmp/err" &&
			hc=$("$hsize" -A "$tmp/$prog.a64.elf" |
				awk '$1 ~ /^\.(text|rodata|data)/ { s += $2 } END { if (NR) print s + 0 }')
	fi
	[ -n "$hc" ] || hc=$(old "$prog" $((col + 1)))   # col is 23 here: Gyr's, then clang's
	[ -n "$hc" ] || hc=-
	hwas=$(old "$prog" "$col")
	if [ "$hc" = - ]; then hr=-; else hr=$(awk -v m="$ha" -v c="$hc" 'BEGIN { printf "%.2f", m / c }'); fi
	printf ' %6s %6s %5s' "$ha" "$hc" "$hr" >>"$tmp/rows"
	if [ -n "$hwas" ] && [ "$ha" -gt "$hwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/host/$prog.gyr for linux-aarch64 grew from $hwas to $ha bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$hwas" ] && [ "$ha" -lt "$hwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/host/$prog.gyr for linux-aarch64 shrank from $hwas to $ha bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$hwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/host/$prog.gyr has no a64 row in $table; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	# the x86-64 columns (task 69): the same port for Linux on x86-64,
	# against bench/c/host/PROG.c by clang -Os --target=x86_64-linux-gnu
	col=$((col + 3))
	hx=$("$GYR" size --std "$root/std" --host linux-x86_64 "bench/host/$prog.gyr" 2>"$tmp/err" |
		awk '$1 == "text" && $3 == "rodata" { print $2 + $4 + $6 }')
	if [ -z "$hx" ]; then
		echo "size.sh: gyr could not build bench/host/$prog.gyr for linux-x86_64:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	hxc=
	if [ -n "$hclang" ]; then
		"$hclang" --target=x86_64-linux-gnu -Os -ffreestanding -nostdlib -static -fno-stack-protector \
			-fno-asynchronous-unwind-tables -fno-unwind-tables -fno-pic -fno-pie -ffunction-sections \
			-fdata-sections -fuse-ld=lld --ld-path="$hlld" -Wl,--gc-sections \
			-o "$tmp/$prog.x64.elf" "bench/c/host/$prog.c" 2>"$tmp/err" &&
			hxc=$("$hsize" -A "$tmp/$prog.x64.elf" |
				awk '$1 ~ /^\.(text|rodata|data)/ { s += $2 } END { if (NR) print s + 0 }')
	fi
	[ -n "$hxc" ] || hxc=$(old "$prog" $((col + 1)))
	[ -n "$hxc" ] || hxc=-
	hxwas=$(old "$prog" "$col")
	if [ "$hxc" = - ]; then hxr=-; else hxr=$(awk -v m="$hx" -v c="$hxc" 'BEGIN { printf "%.2f", m / c }'); fi
	printf ' %6s %6s %5s' "$hx" "$hxc" "$hxr" >>"$tmp/rows"
	if [ -n "$hxwas" ] && [ "$hx" -gt "$hxwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/host/$prog.gyr for linux-x86_64 grew from $hxwas to $hx bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$hxwas" ] && [ "$hx" -lt "$hxwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/host/$prog.gyr for linux-x86_64 shrank from $hxwas to $hx bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$hxwas" ] && [ "$update" != 1 ]; then
		echo "size.sh: bench/host/$prog.gyr has no x64 row in $table; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	printf '\n' >>"$tmp/rows"
	if [ -n "$was3" ] && [ "$m3" -gt "$was3" ] && [ "$update" != 1 ]; then
		echo "size.sh: $src for the rp2350 grew from $was3 to $m3 bytes; update $table (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$was3" ] && [ "$m3" -lt "$was3" ] && [ "$update" != 1 ]; then
		echo "size.sh: $src for the rp2350 shrank from $was3 to $m3 bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$was3" ] && [ "$update" != 1 ]; then
		echo "size.sh: $src has no rp2350 row in $table; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	if [ "$a3" != - ] && [ "$m3" -gt "$a3" ]; then
		echo "size.sh: $src is $m3 bytes for the rp2350, more than arm-none-eabi-gcc's $a3"
		fail=1
	fi
done

# The Phase 2 gate's rows (task 29, docs/hw.md §13): the programs of the
# concept's table on both Cortex-M parts, the line from bench/gates.txt
# (the one place of the numbers, which test/rp2350/run.sh and
# test/exec/full/run.sh enforce), into bench/sizes_gate.txt with the five
# programs above. Fails when one is over its line, or larger than
# bench/sizes_gate.txt says without UPDATE=1; a row that shrank is reported.
md=bench/sizes_gate.txt
lim() { awk -v n="$1" '$1 == n { print $2 }' bench/gates.txt; }
# oldmd KEY COLUMN: the committed number (5 = RP2040, 6 = RP2350), or empty.
oldmd() {
	[ -f "$md" ] && awk -F'|' -v k="\`$1\`" -v c="$2" '{ x = $2; gsub(/ /, "", x) }
		x == k { v = $c; gsub(/[^0-9]/, "", v); print v }' "$md"
}
: >"$tmp/gaterows"
# gaterow KEY LINE DIR "RP2040 ARGS" "RP2350 ARGS" ["RISC-V ARGS" ["RV32E ARGS"]]:
# gyr size's flash bytes of each (the RP2350's Hazard3 cores and the rv32e
# test part, Phase 3 task 50: "-" or absent for none), run in DIR, checked
# and kept for the table; the RISC-V column against the rv_KEY line
gaterow() {
	key=$1 line=- rvline=-
	[ "$2" = - ] || line=$(lim "$2")
	[ "$2" = - ] || rvline=$(lim "rv_$2")
	[ -n "$rvline" ] || rvline=-
	printf '%s' "$key" >>"$tmp/gaterows"
	for part in rp2040 rp2350 riscv rv32e; do
		case $part in
		rp2040) args=$4 col=5 ;;
		rp2350) args=$5 col=6 ;;
		riscv) args=${6:--} col=7 ;;
		rv32e) args=${7:--} col=8 ;;
		esac
		if [ "$args" = - ]; then
			printf ' -' >>"$tmp/gaterows"
			continue
		fi
		# shellcheck disable=SC2086
		n=$(cd "$3" && "$GYR" size $args 2>"$tmp/err" | awk 'NR == 1 && $1 == "flash" { print $2 }')
		if [ -z "$n" ]; then
			echo "size.sh: gyr could not build $args:" >&2
			cat "$tmp/err" >&2
			exit 2
		fi
		was=$(oldmd "$key" "$col")
		if [ -n "$was" ] && [ "$n" -gt "$was" ] && [ "$update" != 1 ]; then
			echo "size.sh: $args grew from $was to $n bytes; update $md (UPDATE=1 bench/size.sh) in the same commit"
			fail=1
		elif [ -n "$was" ] && [ "$n" -lt "$was" ] && [ "$update" != 1 ]; then
			echo "size.sh: $args shrank from $was to $n bytes; UPDATE=1 bench/size.sh records it"
		elif [ -z "$was" ] && [ "$update" != 1 ]; then
			echo "size.sh: $args has no number in $md; UPDATE=1 bench/size.sh adds it"
			fail=1
		fi
		if [ "$part" = rp2350 ] && [ "$line" != - ] && [ "$n" -gt "$line" ]; then
			echo "size.sh: $args is $n bytes, over its line of $line (bench/gates.txt)"
			fail=1
		fi
		if [ "$part" = riscv ] && [ "$rvline" != - ] && [ "$n" -gt "$rvline" ]; then
			echo "size.sh: $args is $n bytes, over its line of $rvline (bench/gates.txt, rv_$key)"
			fail=1
		fi
		printf ' %s' "$n" >>"$tmp/gaterows"
	done
	printf ' %s %s\n' "$line" "$rvline" >>"$tmp/gaterows"
}
gaterow blink blink "$root" "test/hw/rp2040/blink" "test/hw/rp2350/blink" "test/hw/rp2350-riscv/blink" \
	"test/hw/rp2040/blink --target rv32e"
gaterow echo echo "$root" "test/hw/echo --target rp2040" "test/hw/echo --target rp2350" "test/hw/echo --target rp2350-riscv" \
	"test/hw/echo --target rv32e --exec micro"
gaterow echo_micro - "$root" "test/hw/echo --target rp2040 --exec micro" "test/hw/echo --target rp2350 --exec micro" \
	"test/hw/echo --target rp2350-riscv --exec micro" "test/hw/echo --target rv32e --exec micro"
gaterow three three "$root/test/exec/full/three" "three.gyr --target rp2040" "three.gyr --target rp2350" \
	"three.gyr --target rp2350-riscv" "three.gyr --target rv32e --exec full"
gaterow gate gate "$root" "std/drivers/ws2812/examples/two_cores.gyr --target rp2040" \
	"std/drivers/ws2812/examples/two_cores.gyr --target rp2350" "std/drivers/ws2812/examples/two_cores.gyr --target rp2350-riscv"
gaterow rehearsal rehearsal "$root" "test/rp2040/gate --target rp2040" "test/rp2040/gate --target rp2350"
gaterow rehearsal_full rehearsal "$root" "test/rp2040/gate --target rp2040 --exec full" \
	"test/rp2040/gate --target rp2350 --exec full"
gaterow two_cores two_cores "$root" "test/rp2350/two_cores --target rp2040" "test/rp2350/two_cores --target rp2350"

# The ESP32-C3's column (Phase 3 task 56, docs/rv32.md, docs/esp.md §12):
# the gate's kinds of program compiled for the C3 (test/esp/sim/), gyr
# size's flash bytes (the code and the flash data, not the 64 KB page the
# application image pads between them) and the application image's file;
# into bench/sizes.md, failing when one grows without UPDATE=1. The beacon
# (Phase 3 task 61, docs/beacon.md §3) is Gyr's bytes beside the BLE blob,
# gyr size's "gyr code" line, held to bench/gates.txt's c3_beacon line.
: >"$tmp/c3rows"
c3row() {
	key=$1
	shift
	n=$(cd "$root/test/esp/sim" && "$GYR" size --std ../../../std --target esp32c3 "$@" 2>"$tmp/err" |
		awk 'NR == 1 && $1 == "flash" { print $2 }')
	(cd "$root/test/esp/sim" && "$GYR" build --std ../../../std --target esp32c3 "$@" -o "$tmp/c3.bin" \
		>/dev/null 2>&1)
	b=$(wc -c <"$tmp/c3.bin" 2>/dev/null | tr -d ' ')
	if [ -z "$n" ] || [ -z "$b" ]; then
		echo "size.sh: gyr could not build test/esp/sim/$* for the esp32c3:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	was=$(oldmd "c3_$key" 4)
	if [ -n "$was" ] && [ "$n" -gt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: test/esp/sim/$* for the esp32c3 grew from $was to $n bytes; update $md (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$was" ] && [ "$n" -lt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: test/esp/sim/$* for the esp32c3 shrank from $was to $n bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: test/esp/sim/$* has no esp32c3 number in $md; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	printf 'c3_%s %s %s\n' "$key" "$n" "$b" >>"$tmp/c3rows"
}
c3row blink blink.gyr
c3row echo echo.gyr
c3row sensor aht20.gyr
c3row tasks three.gyr --exec full

# The source spans survive inlining. Check that the verbose module rows
# (including the remainder) explain the same total and binding subtotal.
check_modules() {
	if ! awk -v total="$1" -v bindings="$2" '
		$1 == "module:" { sum += $3; if ($NF == "[binding]") bound += $3 }
		END { exit !(sum == total && bound == bindings && bound > 0) }
	' "$tmp/err"; then
		echo "size.sh: module sizes do not account for $1 Gyr bytes ($2 binding)" >&2
		grep '^module:' "$tmp/err" >&2
		exit 2
	fi
}

# the beacon: gyr size's gyr code line (docs/link.md §8.1), its program's
# and its blob's parts, and the application image
bdir=$root/test/hw/esp32c3/beacon/src
"$GYR" size -v --std "$root/std" "$bdir/main.gyr" >"$tmp/beacon" 2>"$tmp/err"
n=$(awk '$1 == "gyr" && $2 == "code" { print $3 }' "$tmp/beacon")
bprog=$(awk '$1 == "gyr" && $2 == "code" { print $12 }' "$tmp/beacon")
bbind=$(awk '$1 == "gyr" && $2 == "code" { print $16 }' "$tmp/beacon")
(cd "$bdir" && "$GYR" build --std "$root/std" main.gyr -o "$tmp/beacon.bin" >/dev/null 2>&1)
b=$(wc -c <"$tmp/beacon.bin" 2>/dev/null | tr -d ' ')
if [ -z "$n" ] || [ -z "$b" ]; then
	echo "size.sh: gyr could not build test/hw/esp32c3/beacon for the esp32c3:" >&2
	cat "$tmp/err" >&2
	exit 2
fi
check_modules "$n" "$bbind"
check_memory() {
	first=$(sed -n 1p)
	for metric in ram stack; do
		limit=$(lim "${1}_$metric")
		used=$(printf '%s\n' "$first" | awk -v m="$metric" '{for (i=1; i<NF; i++) if ($i==m) print $(i+1)}')
		if ! awk -v n="$used" -v max="$limit" 'BEGIN {exit !(n ~ /^[0-9]+$/ && max ~ /^[0-9]+$/ && n+0 <= max+0)}'; then
			echo "size.sh: $1 $metric ${used:-missing}, ceiling ${limit:-missing}"
			fail=1
		fi
	done
}
check_memory c3_beacon <"$tmp/beacon"
line=$(lim c3_beacon)
was=$(oldmd c3_beacon 4)
if [ -n "$line" ] && [ "$n" -gt "$line" ]; then
	echo "size.sh: the beacon has $n bytes of Gyr code, more than bench/gates.txt's c3_beacon line of $line"
	fail=1
elif [ -n "$was" ] && [ "$n" -ne "$was" ] && [ "$update" != 1 ]; then
	echo "size.sh: the beacon's Gyr code went from $was to $n bytes; UPDATE=1 bench/size.sh records it"
	[ "$n" -gt "$was" ] && fail=1
elif [ -z "$was" ] && [ "$update" != 1 ]; then
	echo "size.sh: the beacon has no esp32c3 number in $md; UPDATE=1 bench/size.sh adds it"
	fail=1
fi
printf 'c3_beacon %s %s %s %s\n' "$n" "$b" "$bprog" "$bbind" >>"$tmp/c3rows"

# The web-server gate (Phase 3 task 64, docs/wifi.md §8): the concept's web
# server on the C3 over the Wi-Fi driver, test/hw/esp32c3/web/web.gyr, its
# gyr size lines: the Gyr code (`gyr code`, docs/link.md §8.1), the
# stack's RAM (`net`), the blob (`linked C objects`), the blob heap;
# into bench/sizes.md, failing when the Gyr code grows without UPDATE=1.
# The plan's line of 12 KB of Gyr code is not met (docs/wifi.md §8 says by
# how much and where); the number only tightens.
web=$(cd "$root/test/hw/esp32c3/web" && "$GYR" size -v --std ../../../../std web.gyr 2>"$tmp/err")
http_gyr=$(printf '%s\n' "$web" | awk '$1 == "gyr" && $2 == "code" { print $3 }')
http_net=$(printf '%s\n' "$web" | awk '$1 == "net" { print $3 }')
http_blob=$(printf '%s\n' "$web" | awk '$1 == "linked" && $2 == "C" { print $5 }')
http_heap=$(printf '%s\n' "$web" | awk '$1 == "blob" && $2 == "heap" { print $5 }')
http_flash=$(printf '%s\n' "$web" | awk 'NR == 1 && $1 == "flash" { print $2 }')
if [ -z "$http_gyr" ] || [ -z "$http_blob" ] || [ -z "$http_heap" ] || [ -z "$http_net" ]; then
	echo "size.sh: gyr could not size test/hw/esp32c3/web/web.gyr:" >&2
	cat "$tmp/err" >&2
	exit 2
fi
check_modules "$http_gyr" "$(printf '%s\n' "$web" | awk '$1 == "gyr" && $2 == "code" { print $16 }')"
printf '%s\n' "$web" >"$tmp/web"
check_memory http <"$tmp/web"
line=$(lim http)
was=$(oldmd http 4)
if [ -n "$line" ] && [ "$http_gyr" -gt "$line" ]; then
	echo "size.sh: the web server has $http_gyr bytes of Gyr code, more than bench/gates.txt's http line of $line"
	fail=1
elif [ -n "$was" ] && [ "$http_gyr" -gt "$was" ] && [ "$update" != 1 ]; then
	echo "size.sh: the web server's Gyr code grew from $was to $http_gyr bytes; update $md (UPDATE=1 bench/size.sh) in the same commit"
	fail=1
elif [ -z "$was" ] && [ "$update" != 1 ]; then
	echo "size.sh: the web server has no row in $md; UPDATE=1 bench/size.sh adds it"
	fail=1
fi
printf 'http %s %s %s %s %s\n' "$http_gyr" "$http_net" "$http_blob" "$http_heap" "$http_flash" >>"$tmp/c3rows"

# The hosts' hello (Phase 4 tasks 70 and 81, docs/host.md §10):
# bench/host/hello.gyr as a static ELF for Linux on AArch64 and on x86-64 and
# as a Mach-O for macOS, gyr size's image line and wc -c of the file gyr
# build writes (they must agree), against bench/gates.txt's host_elf and
# host_macho lines; into bench/sizes.md, failing when one grows without
# UPDATE=1.
: >"$tmp/hostrows"
hostrow() {
	key=$1
	h=$2
	gate=$3
	n=$("$GYR" size --std "$root/std" --host "$h" "$root/bench/host/hello.gyr" 2>"$tmp/err" |
		awk '$2 == "image:" { print $(NF - 1) }')
	(cd "$tmp" && "$GYR" build --std "$root/std" --host "$h" "$root/bench/host/hello.gyr" -o "$tmp/$key" \
		>/dev/null 2>&1)
	b=$(wc -c <"$tmp/$key" 2>/dev/null | tr -d ' ')
	if [ -z "$n" ] || [ -z "$b" ]; then
		echo "size.sh: gyr could not build bench/host/hello.gyr for $h:" >&2
		cat "$tmp/err" >&2
		exit 2
	fi
	line=$(lim "$gate")
	was=$(oldmd "$key" 4)
	if [ "$n" != "$b" ]; then
		echo "size.sh: hello for $h: gyr size says $n bytes, the file has $b"
		fail=1
	elif [ -n "$line" ] && [ "$n" -gt "$line" ]; then
		echo "size.sh: hello for $h is $n bytes, over bench/gates.txt's $gate line of $line"
		fail=1
	elif [ -n "$was" ] && [ "$n" -gt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: hello for $h grew from $was to $n bytes; update $md (UPDATE=1 bench/size.sh) in the same commit"
		fail=1
	elif [ -n "$was" ] && [ "$n" -lt "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: hello for $h shrank from $was to $n bytes; UPDATE=1 bench/size.sh records it"
	elif [ -z "$was" ] && [ "$update" != 1 ]; then
		echo "size.sh: hello for $h has no row in $md; UPDATE=1 bench/size.sh adds it"
		fail=1
	fi
	printf '%s %s %s %s\n' "$key" "$n" "$b" "$line" >>"$tmp/hostrows"
}
hostrow host_linux_aarch64 linux-aarch64 host_elf
hostrow host_linux_x86_64 linux-x86_64 host_elf
hostrow host_macos_aarch64 macos-aarch64 host_macho

# The bridge (Phase 4 task 80, docs/hal_linux.md §7): the AHT20 driver,
# unchanged, over hal.linux.i2c, as a static ELF for Linux on AArch64
# (test/hal_linux/aht20.gyr): gyr size's image, which run.sh runs against
# i2c-stub in a VM; the reading of a real sensor on a Raspberry Pi 5 waits
# for a board (the deferral is the row's text).
bridge=$("$GYR" size --std "$root/std" --host linux-aarch64 "$root/test/hal_linux/aht20.gyr" 2>"$tmp/err" |
	awk '$2 == "image:" { print $(NF - 1) }')
if [ -z "$bridge" ]; then
	echo "size.sh: gyr could not build test/hal_linux/aht20.gyr for linux-aarch64:" >&2
	cat "$tmp/err" >&2
	exit 2
fi
was=$(oldmd host_bridge 4)
if [ -n "$was" ] && [ "$bridge" -gt "$was" ] && [ "$update" != 1 ]; then
	echo "size.sh: the bridge grew from $was to $bridge bytes; update $md (UPDATE=1 bench/size.sh) in the same commit"
	fail=1
elif [ -z "$was" ] && [ "$update" != 1 ]; then
	echo "size.sh: the bridge has no row in $md; UPDATE=1 bench/size.sh adds it"
	fail=1
fi
printf 'host_bridge %s\n' "$bridge" >>"$tmp/hostrows"

if [ "$update" = 1 ]; then
	{
		echo "# Flash bytes of the five bench programs (bench/size.sh): Gyr's image"
		echo "# (gyr size --target attiny85) and avr-gcc -Os -mmcu=attiny85 (.text +"
		echo "# .data), and Gyr / C. Regenerate with UPDATE=1 bench/size.sh in the"
		echo "# commit that changes a size; CI fails when a Gyr row grows otherwise,"
		echo "# when blink passes 120 bytes, or when a ratio passes 1.10. Where Gyr"
		echo "# is larger, the reason is in the notes below the table. The last three"
		echo "# columns are the RP2040's (Phase 2, task 25): gyr size --target rp2040"
		echo "# of bench/rp2040/ less the 256 bytes of boot2, arm-none-eabi-gcc -Os of"
		echo "# bench/c/rp2040/ (the bytes of the binary, from 0x10000100: no boot2"
		echo "# either), and Gyr / C, which may not pass 1.00. The last three are the"
		echo "# RP2350's (task 27): gyr size --target rp2350 (the image, IMAGE_DEF"
		echo "# block included; no second stage), arm-none-eabi-gcc -mcpu=cortex-m33"
		echo "# -Os of bench/c/rp2350/ (its vector table and IMAGE_DEF too), and"
		echo "# Gyr / C, which may not pass 1.00 either (tasks 25/27's size work)."
		echo "# The RISC-V columns (Phase 3 task 48, docs/rv32.md): bench/rp2040/ on"
		echo "# the RV32 test parts against riscv64-elf-gcc -Os, each Gyr, C, ratio:"
		echo "# rv32 (rv32full: RV32IMAC + Zba/Zbb/Zbs, compressed; C -march="
		echo "# rv32imac_zba_zbb_zbs), noc (the same, opt = \"speed\": no compressed"
		echo "# forms; C rv32ima_zba_zbb_zbs), nozb (rv32noa, RV32IMC; C rv32imc),"
		echo "# rv32e (rv32e, RV32EC; C rv32ec_zicsr -mabi=ilp32e). Not gated: where"
		echo "# Gyr is larger, the reason is in the notes. The AArch64 columns"
		echo "# (Phase 4 task 79): bench/host/'s ports of the five as static ELFs"
		echo "# for Linux on AArch64, gyr size --host linux-aarch64's text + rodata"
		echo "# + data, against bench/c/host/ by clang -Os --target=aarch64-linux-gnu"
		echo "# and ld.lld, .text + .rodata + .data. Not gated. The x86-64 columns"
		echo "# (Phase 4 task 69): the same ports for Linux on x86-64, gyr size --host"
		echo "# linux-x86_64 against clang -Os --target=x86_64-linux-gnu. Not gated."
		printf '%-10s %6s %8s %6s %7s %8s %6s %7s %8s %6s %6s %6s %5s %6s %6s %5s %6s %6s %5s %6s %6s %5s %6s %6s %5s %6s %6s %5s\n' \
			program gyr avr-gcc ratio rp2040 arm-gcc ratio rp2350 m33-gcc ratio \
			rv32 rv-gcc ratio noc rv-gcc ratio nozb rv-gcc ratio rv32e rv-gcc ratio a64 clang ratio \
			x64 clang ratio
		cat "$tmp/rows"
		[ -f "$table" ] && sed -n '/^# notes/,$p' "$table"
	} >"$tmp/table"
	cp "$tmp/table" "$table"
	echo "size.sh: wrote $table"
fi
# The gate's lines per core (docs/cores.md §8): "core 0 N, core 1 N, shared N"
percore() {
	(cd "$root" && "$GYR" size std/drivers/ws2812/examples/two_cores.gyr --target "$1" 2>/dev/null) |
		awk '$1 == "core" { printf "%score %s %s", s, $2, $4; s = ", " } $1 == "shared" { printf ", shared %s", $3 }'
}
if [ "$update" = 1 ]; then
	# g KEY COLUMN: a gate row's number (2 = RP2040, 3 = RP2350, 4 = the
	# RP2350's Hazard3 cores, 5 = rv32e, 6 = the line, 7 = the RISC-V line)
	g() { awk -v k="$1" -v c="$2" '$1 == k { print $c }' "$tmp/gaterows"; }
	avrblink=$(awk '$1 == "blink" { print $2 }' "$tmp/rows")
	{
		echo "# Flash sizes"
		echo
		echo "Written by \`UPDATE=1 bench/size.sh\` with \`bench/sizes.txt\`; not edited by hand. CI runs"
		echo "\`bench/size.sh\`, which fails when a number here grows without this file being"
		echo "rewritten in the same commit, or when a gate program passes its line. Bytes of"
		echo "flash as \`gyr size\` counts them: the whole image (vector table, IMAGE_DEF block,"
		echo "startup, clock set-up, code, flash data; on the RP2040 the 256-byte second stage"
		echo "too, in the gate's rows)."
		echo
		echo "## The Phase 2 gate"
		echo
		echo "The concept's table of sizes (\"size and speed targets the project commits to\"),"
		echo "its RP2350 (Cortex-M33) column: the line each program stays under. The lines are"
		echo "in \`bench/gates.txt\`, the one place of the numbers: \`test/rp2350/run.sh\` and"
		echo "\`test/exec/full/run.sh\` enforce them in the suite, and this script measures each"
		echo "program here. The RP2350 is the reference part; the RP2040 is shown beside it."
		echo "The RISC-V column is the same programs on the RP2350's Hazard3 cores (Phase 3 task"
		echo "50, \`--target rp2350-riscv\`, docs/hw.md §17), against the RISC-V lines of"
		echo "\`bench/gates.txt\` (\`test/rp2350_riscv/run.sh\` enforces them); RV32E is the"
		echo "CH32V003-shaped test part \`rv32e\` (16 registers, no M, one core, 16 KB), sizes"
		echo "only, the blink the RP2040's (whose registers the part has)."
		echo
		echo "| | program | ATtiny85 | RP2040 | RP2350 | RISC-V | RV32E | line | RISC-V line | measured by | enforced by |"
		echo "|---|---|---:|---:|---:|---:|---:|---:|---:|---|---|"
		echo "| \`blink\` | Blink: the LED on GPIO25 every 500 ms, flashed by copy (\`test/hw/rp2350/blink\`, \`test/hw/rp2040/blink\`) | $avrblink (\`bench/blink.gyr\`; Phase 1's line, 120) | $(g blink 2) | **$(g blink 3)** | $(g blink 4) | $(g blink 5) | $(g blink 6) | $(g blink 7) | \`gyr size test/hw/rp2350/blink\` | \`test/rp2350/run.sh\` |"
		echo "| \`echo\` | UART echo with ring buffer, on the full executor, the parts' default (\`test/hw/echo\`; docs/hw.md §13) | — (soft UART over USI, line 400: not built) | $(g echo 2) | **$(g echo 3)** | $(g echo 4) | $(g echo 5) | $(g echo 6) | $(g echo 7) | \`gyr size test/hw/echo --target rp2350\` | \`test/rp2350/run.sh\` |"
		echo "| \`echo_micro\` | the same echo on the micro executor (two cooperative tasks and one interrupt: the micro executor's kind of program) | — | $(g echo_micro 2) | $(g echo_micro 3) | $(g echo_micro 4) | $(g echo_micro 5) | — | — | \`gyr size test/hw/echo --target rp2350 --exec micro\` | — |"
		echo "| \`three\` | 3 cooperative tasks + 2 ISRs, on the full executor (\`test/exec/full/three/three.gyr\`) | — (line 400, micro executor) | $(g three 2) | **$(g three 3)** | $(g three 4) | $(g three 5) | $(g three 6) | $(g three 7) | \`gyr size --target rp2350 three.gyr\` in \`test/exec/full/three\` | \`test/exec/full/run.sh\` |"
		echo "| \`gate\` | WS2812 on 2 cores, 16 LEDs: the Phase 2 gate (task 42, docs/hw.md §14), the concept's two-core example \`std/drivers/ws2812/examples/two_cores.gyr\`: core 1 drives the strip through the ws2812 driver (PIO) from the \`Spsc\` core 0's animate task fills and logs each frame, core 0's console task echoes UART0; per core on the RP2350: $(percore rp2350); on the RP2040: $(percore rp2040); on the Hazard3 cores: $(percore rp2350-riscv) | — | $(g gate 2) | **$(g gate 3)** | $(g gate 4) | $(g gate 5) | $(g gate 6) | $(g gate 7) | \`gyr size std/drivers/ws2812/examples/two_cores.gyr\` | \`test/rp2350/run.sh\`, \`test/drivers/ws2812/run.sh\` |"
		echo "| \`rehearsal\` | the gate's first rehearsal \`test/rp2040/gate\` (one core, the micro executor, a data stack, a log) | — | $(g rehearsal 2) | $(g rehearsal 3) | $(g rehearsal 4) | $(g rehearsal 5) | $(g rehearsal 6) | $(g rehearsal 7) | \`gyr size test/rp2040/gate --target rp2350\` | \`test/rp2350/run.sh\` |"
		echo "| \`rehearsal_full\` | the rehearsal on the full executor | — | $(g rehearsal_full 2) | $(g rehearsal_full 3) | $(g rehearsal_full 4) | $(g rehearsal_full 5) | $(g rehearsal_full 6) | $(g rehearsal_full 7) | \`gyr size test/rp2040/gate --target rp2350 --exec full\` | \`test/rp2350/run.sh\` |"
		echo "| \`two_cores\` | the rehearsal on two cores (\`test/rp2350/two_cores\`, docs/cores.md §10): core 0 an animate and a console task on the full executor, core 1 driving 16 WS2812 pixels by PIO from the \`Spsc\` ring core 0 fills; line per core in \`gyr size\` | — | $(g two_cores 2) | **$(g two_cores 3)** | $(g two_cores 4) | $(g two_cores 5) | $(g two_cores 6) | $(g two_cores 7) | \`gyr size test/rp2350/two_cores --target rp2350\` | \`test/rp2350/run.sh\` |"
		echo
		echo "Where the Hazard3 cores' image is larger than the M33s' (one line a row):"
		echo
		echo "- \`blink\`: no load from a literal pool: each register's address is \`lui\` and an offset, 4 to 8 bytes where Thumb-2 loads it in 2 from a pool word the program shares; the IMAGE_DEF carries an ENTRY_POINT item (12 bytes), which an Arm image's vector table makes unnecessary."
		echo "- \`echo\`: the same constants, and the trap entry, which stacks in software the registers the Cortex-M33 stacks in hardware (32 bytes against an Arm handler's none); under the concept's 900 bytes since the backend's size work (gp as the statics' base, the scratch registers in the compressed set, docs/hw.md §17)."
		echo "- \`echo_micro\`: as \`echo\`."
		echo "- \`three\`: as \`echo\`; the full executor's run loop and its atomics (\`amoor.w\` on the word around a byte, with its shift) are larger than Thumb-2's \`ldrexb\`/\`strexb\` and literal loads."
		echo "- \`gate\`: as \`three\`, and core 1's PIO program load and the driver's pixel loop, whose register addresses are each a \`lui\`."
		echo
		echo "## The five bench programs against C"
		echo
		echo "\`bench/*.gyr\` (ATtiny85), \`bench/rp2040/*.gyr\` and \`bench/rp2350/*.gyr\` against the"
		echo "same programs in C (\`bench/c/\`) built with avr-gcc and arm-none-eabi-gcc -Os, as"
		echo "\`bench/size.sh\` says; the RP2040's column leaves the second stage out on both"
		echo "sides. The AArch64 column (Phase 4 task 79) is the five ported to a host"
		echo "(\`bench/host/\`: a pin a byte on stdout or a sample from stdin, no delays) as"
		echo "static ELFs for Linux on AArch64, Gyr's text, rodata and data against"
		echo "\`bench/c/host/\` by clang -Os and ld.lld (.text, .rodata, .data), both with their"
		echo "\`_start\`; the x86-64 column (task 69) the same for Linux on x86-64 (clang"
		echo "\`--target=x86_64-linux-gnu\`); recorded, not gated. The ratio is Gyr / C. The notes on what makes"
		echo "each difference are in \`bench/sizes.txt\`."
		echo
		echo "| program | ATtiny85 | avr-gcc | ratio | RP2040 | arm-gcc | ratio | RP2350 | m33-gcc | ratio | RV32 | rv-gcc | ratio | no C | rv-gcc | ratio | no Zb | rv-gcc | ratio | RV32E | rv-gcc | ratio | AArch64 | clang | ratio | x86-64 | clang | ratio |"
		echo "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|"
		awk '{ printf "| %s |", $1; for (i = 2; i <= NF; i++) printf " %s |", $i; printf "\n" }' "$tmp/rows"
		c3() { awk -v k="c3_$1" -v c="$2" '$1 == k { print $c }' "$tmp/c3rows"; }
		echo
		echo "## The ESP32-C3"
		echo
		echo "Phase 3 task 56: the gate's kinds of program compiled for the ESP32-C3 (RV32IMC,"
		echo "its interrupt matrix, the flash data in the cache's data window), from"
		echo "\`test/esp/sim/\`, where each runs in the simulator. Flash is \`gyr size\`'s figure;"
		echo "the application image (\`gyr build -o X.bin\`, docs/esp.md §12) adds its headers"
		echo "and the padding segment that puts the code on the 64 KB page after the data's."
		echo "The beacon and web server explicitly select RV32 \`opt = \"size\"\`."
		echo "See [ESP32-C3 flash analysis](esp32c3.md) for measurements and tradeoffs."
		echo "The beacon is gated. Its column is Gyr's"
		echo "bytes beside the BLE blob, \`gyr size\`'s \`gyr code\` line (docs/link.md §8.1),"
		echo "held to \`bench/gates.txt\`'s \`c3_beacon\` line; the others are recorded."
		echo
		echo "| | program | ESP32-C3 | application image | measured by |"
		echo "|---|---|---:|---:|---|"
		echo "| \`c3_blink\` | Blink: the SuperMini's LED (GPIO8) every 500 ms on the executor | $(c3 blink 2) | $(c3 blink 3) | \`gyr size --target esp32c3 blink.gyr\` |"
		echo "| \`c3_echo\` | UART echo with ring buffer, the receiver asleep on its interrupt | $(c3 echo 2) | $(c3 echo 3) | \`gyr size --target esp32c3 echo.gyr\` |"
		echo "| \`c3_sensor\` | log_temp: the AHT20 driver on I2C0, the log on the USB-Serial-JTAG console | $(c3 sensor 2) | $(c3 sensor 3) | \`gyr size --target esp32c3 aht20.gyr\` |"
		echo "| \`c3_tasks\` | 3 cooperative tasks + 2 ISRs on the full executor | $(c3 tasks 2) | $(c3 tasks 3) | \`gyr size --target esp32c3 --exec full three.gyr\` |"
		echo "| \`c3_beacon\` | The BLE beacon (Phase 3 gate): the AHT20, a Sample advertised over Espressif's controller and COBS-framed on the console; Gyr's bytes beside the blob | $(c3 beacon 2) | $(c3 beacon 3) | \`gyr size\` of \`test/hw/esp32c3/beacon\`, its \`gyr code\` line |"
		echo
		echo "The beacon's $(c3 beacon 2) bytes are $(c3 beacon 4) of the program (the executor, drivers.ble,"
		echo "the AHT20 driver, the I2C and console HAL, std.bytes, the startup and runtime)"
		echo "and $(c3 beacon 5) of the modules that bind the blob (the blob OS layer, the controller's"
		echo "binding and its generated \`c.esp_ble\`); the blob itself, Espressif's archives"
		echo "and the layer's C half, is on \`gyr size\`'s \`linked C objects\` line, about"
		echo "320 KB. The current goal is $(lim c3_beacon) bytes. The original was 6144."
		h() { awk -v c="$1" '$1 == "http" { print $c }' "$tmp/c3rows"; }
		echo
		echo "## The web-server gate"
		echo
		echo "The concept's web server on the ESP32-C3,"
		echo "\`test/hw/esp32c3/web/web.gyr\`, joined to a WPA2-PSK network by \`wifi.join\` and"
		echo "serving 64 connections over Gyr's own TCP/IP on the Wi-Fi driver's frames. The"
		echo "columns are \`gyr size\`'s lines: the Gyr code (\`gyr code\`, the image less the"
		echo "linked C objects), the stack's RAM at 64 connections (\`net\`), the blob's flash"
		echo "(\`linked C objects\`: Espressif's archives and the layer's C halves) and its"
		echo "heap (\`blob heap\`); the whole image's flash beside"
		echo "them. The current goal is 53248 bytes. The original was 12288."
		echo "\`bench/gates.txt\`'s \`http\` line holds the number, which only tightens."
		echo
		echo "| | program | Gyr code | ceiling | network RAM | blob | blob heap | flash | measured by |"
		echo "|---|---|---:|---:|---:|---:|---:|---:|---|"
		echo "| \`http\` | the web server: 64 connections, / from flash, /temp the AHT20 as JSON, keep-alive, the 10 s timeout | $(h 2) | $(lim http) | $(h 3) | $(h 4) | $(h 5) | $(h 6) | \`gyr size web.gyr\` in \`test/hw/esp32c3/web\` |"
		hr() { awk -v k="$1" -v c="$2" '$1 == k { print $c }' "$tmp/hostrows"; }
		echo
		echo "## The hosts"
		echo
		echo "Phase 4 (docs/host.md §10): \`bench/host/hello.gyr\`, hello, world through the"
		echo "manifest's \`sys_write\`, as each host's executable. The image is \`gyr size\`'s"
		echo "figure, the file \`wc -c\` of what \`gyr build\` writes; they agree. The lines are"
		echo "\`bench/gates.txt\`'s: a static ELF at most 1 KB (task 70: one \`PT_LOAD\` and"
		echo "\`PT_GNU_STACK\`, no section headers), a Mach-O at most 20 KB (task 81: the floor"
		echo "of 16 KB pages, \`__TEXT\` one page, \`__LINKEDIT\` with the binds and the ad hoc"
		echo "signature of task 82)."
		echo
		echo "| | program | image | file | line | measured by |"
		echo "|---|---|---:|---:|---:|---|"
		echo "| \`host_linux_aarch64\` | hello as a static ELF for Linux on AArch64 | $(hr host_linux_aarch64 2) | $(hr host_linux_aarch64 3) | $(hr host_linux_aarch64 4) | \`gyr size --host linux-aarch64 bench/host/hello.gyr\` |"
		echo "| \`host_linux_x86_64\` | hello as a static ELF for Linux on x86-64 | $(hr host_linux_x86_64 2) | $(hr host_linux_x86_64 3) | $(hr host_linux_x86_64 4) | \`gyr size --host linux-x86_64 bench/host/hello.gyr\` |"
		echo "| \`host_macos_aarch64\` | hello as a Mach-O for macOS on Apple silicon, signed ad hoc | $(hr host_macos_aarch64 2) | $(hr host_macos_aarch64 3) | $(hr host_macos_aarch64 4) | \`gyr size --host macos-aarch64 bench/host/hello.gyr\` |"
		echo
		echo "The bridge (Phase 4 task 80, docs/hal_linux.md §7): the AHT20 driver,"
		echo "unchanged, over the hosted HAL's I2C (\`hal.linux.i2c\`), as a static ELF for"
		echo "Linux on AArch64. \`test/hal_linux/run.sh\` runs it against i2c-stub, the"
		echo "kernel's simulated SMBus device, in the podman machine's VM (or on an arm64"
		echo "runner that loads modules). Deferred until a board arrives: the line that"
		echo "reads a real AHT20 on a Raspberry Pi 5's I2C (\`/dev/i2c-1\`, through"
		echo "I2C_RDWR, which i2c-stub cannot take), after which \`raspberrypi5\` joins"
		echo "\`tested_on\` in \`std/drivers/aht20/gyr.toml\`."
		echo
		echo "| | program | image | kernel test | deferred | measured by |"
		echo "|---|---|---:|---|---|---|"
		echo "| \`host_bridge\` | the AHT20 driver over \`hal.linux.i2c\` (\`test/hal_linux/aht20.gyr\`) | $(hr host_bridge 2) | i2c-stub (Linux AArch64 fixture) | a real AHT20 on a Raspberry Pi 5; \`raspberrypi5\` in \`tested_on\` | \`gyr size --host linux-aarch64 test/hal_linux/aht20.gyr\` |"
	} >"$md"
	echo "size.sh: wrote $md"
fi
GYR="$GYR" UPDATE="$update" sh bench/net.sh || fail=1
cat "$tmp/gaterows"
cat "$tmp/c3rows"
cat "$tmp/hostrows"
cat "$tmp/rows"
exit $fail
