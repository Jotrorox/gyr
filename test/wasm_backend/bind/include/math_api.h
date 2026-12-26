#ifndef __wasm32__
#error expected a WebAssembly target
#endif

#include <stddef.h>

struct Range {
    long first;
    const unsigned char *ptr;
    double factor;
};

double transform(double value, size_t count);
#ifdef __wasm_simd128__
#define LANES 16
#else
#define LANES 1
#endif

#ifdef __wasi__
#define IS_WASI 1
#else
#define IS_WASI 0
#endif
