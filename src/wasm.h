#ifndef GYR_WASM_H
#define GYR_WASM_H

#include "a64.h"

/* WASI runners may reserve statuses >= 126. Driver-launched modules
 * report the full byte on stderr and exit with an in-range status. */
#define WASM_RECORD "\036"
#define WASM_STATUS_TAG WASM_RECORD "gyr: exit "
#define WASM_STATICS_TAG WASM_RECORD "gyr: statics "
#define WASM_STATUS_FALLBACK 125

/* Direct WebAssembly generation (docs/wasm.md). The common host image
 * carries the bytes and the driver's static and trap records. Its storage
 * belongs to ir, including the listing when requested. */
struct wasm_options {
	unsigned flags;
	int running;
	FILE *listing, *stack;
	int import_memory;
	uint32_t initial_pages, max_pages;  /* zero leaves the choice to the compiler or engine */
};
struct a64_image *wasm_build(struct ir_program *ir, const struct wasm_options *opts);
void wasm_print_size(const struct a64_image *img, FILE *out);

#endif
