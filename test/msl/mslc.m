/* test/msl/mslc.m: the OS's Metal compiler on a source the msl engine
 * wrote (docs/gpu.md §10.7), as gpu.metal's prog_load compiles it: fast
 * math off (MTLMathModeSafe and precise functions on macOS 15 and later,
 * else fastMathEnabled = NO), every function of the library made, a
 * compute pipeline state for each kernel. Built and run by
 * test/msl/fixture.sh, never by the suite (a test-only tool, as spirv-val
 * is for test/spirv): it prints the source's bytes, its FNV-1a and
 * "valid", or the compiler's message.
 *
 *     mslc FILE.metal
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: mslc FILE.metal\n");
		return 2;
	}
	FILE *f = fopen(argv[1], "rb");
	if (!f) {
		perror(argv[1]);
		return 2;
	}
	static char buf[1 << 20];
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	unsigned h = 0x811C9DC5u;
	for (size_t i = 0; i < n; i++)
		h = (h ^ (unsigned char)buf[i]) * 0x01000193u;
	@autoreleasepool {
		id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
		if (!dev) {
			printf("%zu %08x no-device\n", n, h);
			return 1;
		}
		MTLCompileOptions *o = [MTLCompileOptions new];
		if ([o respondsToSelector:@selector(setMathMode:)]) {
			o.mathMode = MTLMathModeSafe;
			o.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
		} else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			o.fastMathEnabled = NO;
#pragma clang diagnostic pop
		}
		NSError *e = nil;
		id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:buf] options:o error:&e];
		if (!lib) {
			printf("%zu %08x refused\n%s\n", n, h, [[e localizedDescription] UTF8String]);
			return 1;
		}
		for (NSString *name in [lib functionNames]) {
			id<MTLFunction> fn = [lib newFunctionWithName:name];
			if (fn.functionType == MTLFunctionTypeKernel &&
			    ![dev newComputePipelineStateWithFunction:fn error:&e]) {
				printf("%zu %08x refused\n%s: %s\n", n, h, [name UTF8String],
				       [[e localizedDescription] UTF8String]);
				return 1;
			}
		}
		/* a warning is no refusal, but the engine writes none */
		if (e) {
			printf("%zu %08x refused\n%s\n", n, h, [[e localizedDescription] UTF8String]);
			return 1;
		}
		printf("%zu %08x valid\n", n, h);
	}
	return 0;
}
