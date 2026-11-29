#!/bin/sh
# Host manifest CLI, host list, 64-bit C ABI, syscall2gyr checks, and the
# host images of test/host/image.sh (docs/host.md).
# Usage: sh test/host/run.sh build/gyr . [TOOLS_DIR]  (default: gyr's
# directory, where meson builds tools/'s programs beside it)
set -eu

gyr=${1:-build/gyr}
root=${2:-.}
tools=${3:-$(dirname "$gyr")}

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-host.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# 1. gyr host list shows the four hosts, one line each (std/hal/hosts holds
# host manifests and nothing else: the hosted HAL is hal.linux, docs/host.md §1).
"$gyr" host list --std "$root/std" > "$tmp/list.out"
grep -q '^linux-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64[[:space:]]*Elf64[[:space:]]*tier 3' "$tmp/list.out"
grep -q '^linux-x86_64[[:space:]]*X86_64[[:space:]]*SysV64[[:space:]]*Elf64[[:space:]]*tier 3' "$tmp/list.out"
grep -q '^macos-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64Darwin[[:space:]]*MachO64[[:space:]]*tier 3' "$tmp/list.out"
grep -q '^windows-x86_64[[:space:]]*X86_64[[:space:]]*Win64[[:space:]]*Pe64[[:space:]]*tier 3' "$tmp/list.out"
nhosts=$(wc -l < "$tmp/list.out")
test "$nhosts" -eq 4

# 2. gyr host list FILE checks a portable program against every host.
"$gyr" host list --std "$root/std" "$root/test/host/linux_aarch64.gyr" > "$tmp/list_file.out"
test "$(grep -c 'checks$' "$tmp/list_file.out")" -eq "$nhosts"

# 3. Hyphenated and underscored CLI host names resolve identically.
"$gyr" check --std "$root/std" --host linux-aarch64 --manifest "$root/test/host/linux_aarch64.gyr" > "$tmp/h1"
"$gyr" check --std "$root/std" --host linux_aarch64 --manifest "$root/test/host/linux_aarch64.gyr" > "$tmp/h2"
diff -u "$tmp/h1" "$tmp/h2"

"$gyr" check --std "$root/std" --host macos-aarch64 --manifest "$root/test/host/macos_aarch64.gyr" > "$tmp/m1"
"$gyr" check --std "$root/std" --host macos_aarch64 --manifest "$root/test/host/macos_aarch64.gyr" > "$tmp/m2"
diff -u "$tmp/m1" "$tmp/m2"

# 4. 64-bit C ABIs in gyr cparse.
cat > "$tmp/abi.h" <<'EOF'
struct Pair { char a; long b; double c; void *p; };
EOF
"$gyr" cparse --abi aarch64 "$tmp/abi.h" | grep -q 'struct Pair: size 32, align 8'
"$gyr" cparse --abi lp64 "$tmp/abi.h" | grep -q 'struct Pair: size 32, align 8'
"$gyr" cparse --abi sysv64 "$tmp/abi.h" | grep -q 'struct Pair: size 32, align 8'
"$gyr" cparse --abi win64 "$tmp/abi.h" | grep -q 'struct Pair: size 24, align 8'

# 5. tools/syscall2gyr on unistd.h and syscall_64.tbl, and Gyr check on its output.
if [ ! -x "$tools/syscall2gyr" ]; then
	echo "host/run.sh: no $tools/syscall2gyr (meson builds it beside gyr)" >&2
	exit 1
fi

cat > "$tmp/unistd.h" <<'EOF'
#define __NR_openat 56
#define __NR_close 57
#define __NR_read 63
#define __NR_write 64
#define __NR_arch_specific_syscall 244
#define __NR_io_uring_setup (__NR_arch_specific_syscall + 181)
EOF
"$tools/syscall2gyr" "$tmp/unistd.h" > "$tmp/gen_unistd.gyr"
grep -q 'pub const SYS_read: u32 = 63' "$tmp/gen_unistd.gyr"
grep -q 'pub const SYS_io_uring_setup: u32 = 425' "$tmp/gen_unistd.gyr"
grep -q 'pub const SYSCALLS: \[Syscall; 5\]' "$tmp/gen_unistd.gyr"

cat >> "$tmp/gen_unistd.gyr" <<'EOF'

fn main() {}
EOF
"$gyr" check --std "$root/std" --host linux-aarch64 "$tmp/gen_unistd.gyr"

cat > "$tmp/syscall_64.tbl" <<'EOF'
0	common	read		sys_read
1	common	write		sys_write
2	common	open		sys_open
512	x32	rt_sigaction	compat_sys_rt_sigaction
EOF
"$tools/syscall2gyr" --abi 64 "$tmp/syscall_64.tbl" > "$tmp/gen_tbl.gyr"
grep -q 'pub const SYS_read: u32 = 0' "$tmp/gen_tbl.gyr"
grep -q 'pub const SYSCALLS: \[Syscall; 3\]' "$tmp/gen_tbl.gyr"
if grep -q 'rt_sigaction' "$tmp/gen_tbl.gyr"; then
	echo "host: x32 syscall leaked into --abi 64 output" >&2
	exit 1
fi

# 5b. A syntax error in a project whose gyr.toml names a host is reported
# once: the program is not loaded again for the host's family after a load
# with errors (task 71's ports printed every diagnostic twice). A syntax
# error case cannot be a golden check case (the round trip), so it is here.
mkdir -p "$tmp/dup"
printf '[target]\nhost = "macos-aarch64"\n' > "$tmp/dup/gyr.toml"
printf 'fn main() {\n    let a = 1\n        + 2\n}\n' > "$tmp/dup/a.gyr"
absgyr=$(cd "$(dirname "$gyr")" && pwd)/$(basename "$gyr")
absroot=$(cd "$root" && pwd)
(cd "$tmp/dup" && "$absgyr" check --std "$absroot/std" a.gyr) > /dev/null 2> "$tmp/dup.err" || true
test "$(grep -c 'error: expected an expression' "$tmp/dup.err")" -eq 1
grep -q '^1 error generated' "$tmp/dup.err"

# 6. The images: hello's sizes, segments and runs, gyr sign, gyr run and
# [run] container (test/host/image.sh; docs/host.md §10, §11).
sh "$root/test/host/image.sh" "$gyr" "$root"

echo "host: ok"
