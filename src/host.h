#ifndef GYR_HOST_H
#define GYR_HOST_H

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

/* Host manifests (Phase 4, docs/host.md).
 *
 * A host manifest is a Gyr module, hal.hosts.NAME in the standard library,
 * that declares HOST, SIGNALS, CAPS, and either SYSCALLS (direct syscall
 * boundary) or IMPORTS (dynamic system library boundary) with the types of
 * hal.host. After comptime_run() evaluates those constants, host_check()
 * populates p->host_mf, validates consistency, checks package tier/requires
 * against host capabilities, and optionally prints the manifest summary. */

enum host_arch {
	HOST_ARCH_AARCH64 = 0,
	HOST_ARCH_X86_64  = 1,
	HOST_ARCH_WASM32  = 2,
};

enum host_os {
	HOST_OS_LINUX   = 0,
	HOST_OS_MACOS   = 1,
	HOST_OS_WINDOWS = 2,
	HOST_OS_WASM    = 3,
	HOST_OS_WASI    = 4,
	HOST_OS_IOS     = 5,
	HOST_OS_IOS_SIM = 6,
	HOST_OS_ANDROID = 7,
};

enum host_abi {
	HOST_ABI_AAPCS64        = 0,
	HOST_ABI_AAPCS64_DARWIN = 1,
	HOST_ABI_SYSV64         = 2,
	HOST_ABI_WIN64          = 3,
	HOST_ABI_WASM32         = 4,
};

enum host_image {
	HOST_IMAGE_ELF64   = 0,
	HOST_IMAGE_MACHO64 = 1,
	HOST_IMAGE_PE64    = 2,
	HOST_IMAGE_WASM    = 3,
};

enum host_link {
	HOST_LINK_STATIC  = 0,
	HOST_LINK_DYNAMIC = 1,
};

enum host_boundary {
	HOST_BOUNDARY_SYSCALL = 0,
	HOST_BOUNDARY_IMPORT  = 1,
};

enum host_wake {
	HOST_WAKE_IO_URING = 0,
	HOST_WAKE_EPOLL    = 1,
	HOST_WAKE_KQUEUE   = 2,
	HOST_WAKE_IOCP     = 3,
	HOST_WAKE_POLL_ONEOFF = 4,
};

enum host_thread {
	HOST_THREAD_CLONE3        = 0,
	HOST_THREAD_PTHREAD       = 1,
	HOST_THREAD_CREATE_THREAD = 2,
	HOST_THREAD_NONE          = 3,
};

#define HOST_MAX_MODES 4
#define HOST_MAX_WAKES 4

struct host_cpu_features {
	uint8_t neon, crc32, aes, sha2, atomics, sve, sse42, avx2, avx512;
};

struct host_caps {
	uint8_t present;
	uint8_t fpu32, fpu64, simd, mmu, os, threads, datastacks, net, fs, gpu;
	uint8_t tier;
};

struct host_syscall {
	const char *name; /* interned */
	uint32_t nr;
	uint8_t args;
};

struct host_import {
	const char *name;   /* interned */
	const char *lib;    /* interned */
	const char *symbol; /* interned */
	uint8_t args;
	uint8_t fixed;      /* the arguments before a variadic C function's "...": VARIADIC's, else args */
};

/* LIBS (docs/host.md §19.1): a shared library by its short name */
/* The libraries GPU's engine names (docs/gpu.md §10.1), added to the
 * image's needed list: the program keeps one of std.gpu's imports. */
struct host_manifest;
void host_add_gpu_libs(struct program *p, struct host_manifest *h, const char *engine);

/* The libraries MODULE_LIBS gives module `mod` (dotted), or a module it is
 * under ("win" for "win.x"), added to h->needed; 1 when an entry gave any. */
int host_add_module_libs(struct program *p, struct host_manifest *h, const char *mod);

struct host_lib {
	const char *name; /* interned: "m" */
	const char *file; /* interned: "libm.so.6", "/usr/lib/libSystem.B.dylib" */
};

#define HOST_MAX_SHARED 32   /* [c] shared, GPU, MODULE_LIBS, and the C library */
#define HOST_MODLIBS_MAX 8   /* MODULE_LIBS' entries */

struct host_signal {
	const char *name; /* interned */
	uint8_t num;
	uint8_t catchable;
};

struct host_manifest {
	struct module *mod;     /* hal.hosts.NAME */
	const char *name;       /* canonical CLI name: "linux-aarch64" */
	const char *mod_name;   /* module directory name: "linux_aarch64" */
	const char *arch_name;  /* "AArch64", "X86_64" */
	const char *os_name;    /* "Linux", "MacOS", "IOS", "IOSSimulator", "Windows", ... */
	const char *abi_name;   /* "Aapcs64", "Aapcs64Darwin", ... */
	const char *image_name; /* "Elf64", "MachO64", "Pe64" */
	const char *boundary_name;
	const char *thread_name;
	uint8_t arch, os, abi, image, boundary, thread_model;
	uint8_t link_modes[HOST_MAX_MODES];
	uint32_t nlink_modes;
	uint8_t wake[HOST_MAX_WAKES];
	uint32_t nwake;
	uint8_t wake_sel;         /* the program's wake source: --wake, [target] wake, else wake[0]
				   * (docs/os.md §3.4) */
	const char *boundary_lib; /* "" for Syscall, library path for Import */
	uint32_t page_size;
	uint32_t macho_minos;      /* LC_BUILD_VERSION: major.minor.patch as 16.8.8, 0 for platform default */
	uint8_t va_bits;          /* manifest default virtual address width */
	uint64_t data_stack;      /* default virtual reservation in bytes */
	const char *reserved_reg; /* e.g. "x18" on Darwin, "" otherwise */
	const char *tls_reg;      /* e.g. "tpidr_el0", "tpidrro_el0" */
	struct host_cpu_features cpu;
	struct host_caps caps;
	struct host_syscall *syscalls;
	uint32_t nsyscalls;
	struct host_import *imports;
	uint32_t nimports;
	struct host_signal *signals;
	uint32_t nsignals;
	const char *loader;       /* PT_INTERP, LC_LOAD_DYLINKER: "" for none */
	struct host_lib *libs;    /* LIBS */
	uint32_t nlibs;
	/* GPU (docs/shader.md §11.1): the engines, the first the default, each
	 * with its std.gpu backend and the LIBS short names it needs */
	struct host_gpu {
		const char *name, *backend, *libs;
	} gpu_engines[4];
	uint32_t ngpu;
	/* MODULE_LIBS (docs/host.md §19.1): the LIBS short names a std
	 * module's code needs, loaded by an image that keeps a function of the
	 * module (std.win's AppKit) */
	struct host_modlibs {
		const char *module, *libs;
	} modlibs[HOST_MODLIBS_MAX];
	uint32_t nmodlibs;
	/* the libraries an image that imports needs (docs/host.md §19.1), in
	 * order: macOS's boundary_lib first, then [c] shared's files, then
	 * Linux's C library (LIBS' "c"); each once */
	const char *needed[HOST_MAX_SHARED];
	uint32_t nneeded;
};

struct host_opts {
	const char *host; /* CLI host name (may use '-' or '_') */
	int dump;         /* print the host table (--manifest) */
	const char *wake; /* --wake NAME; NULL: [target] wake, else the manifest's first */
	FILE *out;        /* where the dump goes; NULL: stdout */
};

static inline int host_is_ios(const struct host_manifest *h)
{
	return h && (h->os == HOST_OS_IOS || h->os == HOST_OS_IOS_SIM);
}

static inline int host_is_mobile(const struct host_manifest *h)
{
	return h && (host_is_ios(h) || h->os == HOST_OS_ANDROID);
}

static inline int host_is_darwin(const struct host_manifest *h)
{
	return h && (h->os == HOST_OS_MACOS || host_is_ios(h));
}

/* Native code linked into a mobile app can call Gyr exports by name.
 * A WebAssembly embedding can do the same, even when it runs main. */
static inline int host_keeps_exports(const struct host_manifest *h)
{
	return h && (h->arch == HOST_ARCH_WASM32 || host_is_mobile(h));
}

/* [c.ios] selects dependencies for both the simulator and the device. */
static inline uint8_t host_c_os(const struct host_manifest *h)
{
	return h->os == HOST_OS_IOS_SIM ? HOST_OS_IOS : h->os;
}

/* Target spellings accepted by both --host and --target. */
const char *host_wasm_name(const char *name);
const char *host_ios_name(const char *name);
const char *host_android_name(const char *name);
const char *host_mobile_name(const char *name);

/* The canonical Apple host name for the C parser before host_check. */
const char *host_darwin_name(const char *name);

/* Normalizes a CLI host name ("linux-aarch64" or "linux_aarch64") to its
 * module name ("linux_aarch64"). Returns 0 on success, -1 if invalid. */
int host_normalize_name(const char *cli_name, char *mod_buf, size_t cap);

/* The host manifest name of the machine gyr runs on ("macos-aarch64"), or
 * NULL when no manifest describes it. `--host native` and gyr.toml's
 * [target] host = "native" name it. */
const char *host_native_name(void);

/* Builds p->host_mf from hal.hosts.NAME after comptime_run(), validates it,
 * checks package capabilities, and dumps it when o->dump is set. Returns
 * the number of errors reported. */
int host_check(struct program *p, const struct host_opts *o);

/* Effective user virtual address bits for h: on Linux hosts, probes
 * /proc/cpuinfo ("address sizes : ... bits virtual") and falls back to
 * h->va_bits when unavailable. */
uint8_t host_va_bits(const struct host_manifest *h);

/* A wake kind's name: "io_uring", "epoll", "kqueue", "iocp". */
const char *host_wake_name(uint8_t w);

/* Prints the host manifest summary (used by `gyr check --manifest --host`). */
void host_print(const struct host_manifest *h, FILE *out);

/* The file a [c] shared entry NAME names (docs/host.md §19.1): NAME itself
 * when it holds a '.' or a '/', else LIBS' file for it, NULL when LIBS has
 * none. */
const char *host_shared_file(const struct host_manifest *h, const char *name);

/* Queries on a checked host manifest. */
const struct host_syscall *host_syscall(const struct host_manifest *h, const char *name);
const struct host_import *host_import(const struct host_manifest *h, const char *name);
const struct host_signal *host_signal(const struct host_manifest *h, const char *name);
int host_has_feature(const struct host_manifest *h, const char *feat);
int host_supports_link(const struct host_manifest *h, uint8_t mode);
const char *host_cabi_name(const struct host_manifest *h);

#endif
