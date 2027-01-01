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

# 1. gyr host list shows all hosts, one line each (std/hal/hosts holds
# host manifests and nothing else: the hosted HAL is hal.linux, docs/host.md §1).
"$gyr" host list --std "$root/std" > "$tmp/list.out"
grep -q '^linux-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64[[:space:]]*Elf64[[:space:]]*tier 3' "$tmp/list.out"
grep -q '^linux-x86_64[[:space:]]*X86_64[[:space:]]*SysV64[[:space:]]*Elf64[[:space:]]*tier 3' "$tmp/list.out"
grep -q '^macos-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64Darwin[[:space:]]*MachO64[[:space:]]*tier 3' "$tmp/list.out"
grep -q '^ios-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64Darwin[[:space:]]*MachO64[[:space:]]*tier 2' "$tmp/list.out"
grep -q '^ios-sim-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64Darwin[[:space:]]*MachO64[[:space:]]*tier 2' "$tmp/list.out"
grep -q '^windows-x86_64[[:space:]]*X86_64[[:space:]]*Win64[[:space:]]*Pe64[[:space:]]*tier 3' "$tmp/list.out"
nhosts=$(wc -l < "$tmp/list.out")
grep -q '^wasm32 .*Wasm32 .*Wasm' "$tmp/list.out"
grep -q '^wasm32-wasi .*Wasm32 .*Wasm' "$tmp/list.out"
grep -q '^android-aarch64[[:space:]]*AArch64[[:space:]]*Aapcs64[[:space:]]*Elf64[[:space:]]*tier 2' "$tmp/list.out"
grep -q '^android-x86_64[[:space:]]*X86_64[[:space:]]*SysV64[[:space:]]*Elf64[[:space:]]*tier 2' "$tmp/list.out"
test "$nhosts" -eq 10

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

# Both Apple mobile platforms share the Darwin wrappers. Linkable Gyr
# objects leave their libSystem imports for the application linker.
for h in ios-aarch64 ios-sim-aarch64; do
	f="$root/test/host/ios_aarch64.gyr"
	"$gyr" check --std "$root/std" --target "$h" --manifest "$f" > "$tmp/i1"
	"$gyr" check --std "$root/std" --host "$(printf '%s' "$h" | tr - _)" --manifest "$f" > "$tmp/i2"
	diff -u "$tmp/i1" "$tmp/i2"
	grep -q "^host $h " "$tmp/i1"
	grep -q 'UIKit.framework/UIKit' "$tmp/i1"
	if grep -Eq 'AppKit|/opt/homebrew|vulkan' "$tmp/i1"; then
		echo "host: desktop libraries leaked into $h" >&2
		exit 1
	fi
	"$gyr" build --std "$root/std" --target "$h" --lib -o "$tmp/$h.o" "$f" > "$tmp/imports"
	for sym in __NSGetEnviron __NSGetExecutablePath _open _socket _kevent; do
		grep -q "needs $sym " "$tmp/imports"
	done
done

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

# 5c. -o /dev/null on every host image (Mach-O used to write its temporary
# file beside the output, /dev/null.gyr_macho.tmp, and ELF to chmod it).
printf 'fn main() {}\n' > "$tmp/devnull.gyr"
# Git for Windows' sh hands /dev/null to gyr as nul, the null device there
case $(uname -s) in MINGW* | MSYS* | CYGWIN*) devnull=nul ;; *) devnull=/dev/null ;; esac
for h in macos-aarch64 linux-aarch64 linux-x86_64 windows-x86_64; do
	"$gyr" build --std "$root/std" --host "$h" -o /dev/null "$tmp/devnull.gyr" > "$tmp/devnull.out"
	grep -q "^$devnull: $h " "$tmp/devnull.out"
done
test -c /dev/null

# 5c'. gyr build FILE that names no part or host and uses no part's HAL
# builds for the native host, byte for byte what --host native builds
# (docs/toolchain.md); one that uses hal.gpio is still the one error.
# Mach-O signatures include the output basename.
mkdir "$tmp/nat_host" "$tmp/nat_default"
if "$gyr" host list --std "$root/std" > /dev/null 2>&1 &&
	"$gyr" build --std "$root/std" --host native -o "$tmp/nat_host/app" "$tmp/devnull.gyr" > /dev/null 2>&1; then
	"$gyr" build --std "$root/std" -o "$tmp/nat_default/app" "$tmp/devnull.gyr" > /dev/null
	cmp "$tmp/nat_host/app" "$tmp/nat_default/app"
fi
printf 'use hal.gpio\nfn main() -> never { loop {} }\n' > "$tmp/part.gyr"
if "$gyr" build --std "$root/std" -o "$tmp/part.out" "$tmp/part.gyr" 2> "$tmp/part.err"; then
	echo "host: gyr build of a program using hal.gpio with no part succeeded" >&2
	exit 1
fi
grep -q 'no target part or host' "$tmp/part.err"

# 5d. Statics that hold addresses (a table of strings) run natively where
# the image moves when loaded (Mach-O: dyld's rebases), and a .dylib of
# one, called from C, is rebased too.
case $(uname -s)-$(uname -m) in
Darwin-arm64)
	"$gyr" test --std "$root/std" --host native "$root/test/statics/refs.gyr" > "$tmp/refs.out"
	grep -q '^result    4 passed, 0 failed' "$tmp/refs.out"
	if command -v cc > /dev/null 2>&1; then
		cat > "$tmp/refslib.gyr" <<'EOF'
static NAMES: [&[u8]; 2] = ["alpha", "beta"]

pub extern "C" fn name_len(i: u32) -> u32 {
    NAMES[i as usize % 2].len() as u32
}
EOF
		printf 'unsigned name_len(unsigned);\nint main(void) { return name_len(0) != 5 || name_len(1) != 4; }\n' > "$tmp/refsuse.c"
		"$gyr" build --std "$root/std" --lib --host macos-aarch64 -o "$tmp/librefs.dylib" "$tmp/refslib.gyr" > /dev/null
		cc -o "$tmp/refsuse" "$tmp/refsuse.c" -L"$tmp" -lrefs -Wl,-rpath,"$tmp"
		"$tmp/refsuse"
	fi
	;;
esac

# 5e. A Windows image imports each of std's extern "C" functions from the
# DLL its module names (docs/targets.md), with no [c] shared of the
# program's: std.gpu's Vulkan calls from vulkan-1.dll, gpu.vulkan's memcpy
# from the C runtime (#[link("c")]; it once came from vulkan-1.dll, whose
# loader then refused the image), std.win's from user32 and the others.
# A program with no window waits in the port alone: no user32 at all
# (hal.host.app_loop() folds os.msgloop's code away).
cat > "$tmp/wgpu.gyr" <<'EOF'
use gpu
fn main() -> u8 {
    match gpu.open_compute() {
        Ok(g) => {
            if let Ok(b) = gpu.buffer<u32>(&g, 4, gpu.Usage.Storage) {
                var b = b
                let v: u32 = 7
                gpu.set(&mut b, 0, &v)
                gpu.release(b)
            }
            g.close()
            0
        }
        Err(_) => 1,
    }
}
EOF
cat > "$tmp/wwin.gyr" <<'EOF'
use gpu
use win
async fn main() -> u8 {
    match win.open("w", 64, 64) {
        Ok(w) => {
            var w = w
            if let Ok(g) = await gpu.open(&w) {
                g.close()
            }
            let _ = await w.next()
            win.clipboard_set("x")
            w.close()
            0
        }
        Err(_) => 1,
    }
}
EOF
# the DLL each import is listed under in the image's import table
imports_of() {
	awk '/^Section contains the following imports:/ { on = 1; next }
	     on && /^  [^ ].*\.dll$/ { dll = $1; next }
	     on && /^      \[/ { print dll, $NF }' "$1"
}
"$gyr" size --std "$root/std" --host windows-x86_64 "$tmp/wgpu.gyr" > "$tmp/wgpu.size"
imports_of "$tmp/wgpu.size" > "$tmp/wgpu.imp"
grep -q '^vulkan-1\.dll vkCreateInstance$' "$tmp/wgpu.imp"
grep -q '^ucrtbase\.dll memcpy$' "$tmp/wgpu.imp"
! grep -q '^vulkan-1\.dll memcpy$' "$tmp/wgpu.imp"
! grep -q '^user32\.dll ' "$tmp/wgpu.imp"
"$gyr" size --std "$root/std" --host windows-x86_64 "$tmp/wwin.gyr" > "$tmp/wwin.size"
imports_of "$tmp/wwin.size" > "$tmp/wwin.imp"
grep -q '^user32\.dll CreateWindowExW$' "$tmp/wwin.imp"
grep -q '^user32\.dll MsgWaitForMultipleObjectsEx$' "$tmp/wwin.imp"
grep -q '^vulkan-1\.dll vkCreateWin32SurfaceKHR$' "$tmp/wwin.imp"
grep -q '^kernel32\.dll GlobalAlloc$' "$tmp/wwin.imp"

# 6. The images: hello's sizes, segments and runs, gyr sign, gyr run and
# [run] container (test/host/image.sh; docs/host.md §10, §11).
sh "$root/test/host/image.sh" "$gyr" "$root"

echo "host: ok"
