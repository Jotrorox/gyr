# SIMD values in the Gyr WebAssembly interpreter

The interpreter implements the [fixed-width SIMD instructions](https://github.com/WebAssembly/simd/blob/main/proposals/simd/BinarySIMD.md)
and [Relaxed SIMD](https://github.com/WebAssembly/relaxed-simd/blob/main/proposals/relaxed-simd/Overview.md)
in Gyr. It evaluates lanes using scalar operations, so guests can use the same
binary on every supported desktop host without checking the CPU's vector ISA.

Pass vectors as `wasm.v128_value(low, high)`. Both words are unsigned 64-bit
integers. A result with `kind == wasm.V128` holds the low word in `bits` and
the high word in `hi`. Lane zero starts at the least significant bit of the
low word. The instruction determines the lane type. For example, an
`i32x4.add` export can add two vectors with lanes [1, 2, 3, 4].

```gyr
let v = wasm.v128_value(0x0000000200000001, 0x0000000400000003)
let sum = wasm.call(&mut vm, "add", &[v, v]).unwrap()
assert(sum.kind == wasm.V128)
assert(sum.bits == 0x0000000400000002 && sum.hi == 0x0000000800000006)
```

A vector occupies one operand stack entry. Memory transfers use little-endian
byte order. Validation checks the declared alignment and lane indices. An
unaligned address is legal. The interpreter checks the entire transfer range
before writing any bytes, including for lane stores.

## Relaxed SIMD choices

Relaxed SIMD permits several results for some inputs. The interpreter makes
the following choices independently of the host ISA.

- Swizzles zero lanes whose indices exceed 15. Float-to-integer conversions
  saturate and return zero for NaNs.
- Multiply-add and negative multiply-add round the product and the sum
  separately.
- Lane selection uses the mask bit by bit. Minimum and maximum use the
  fixed-width floating-point operations, including their signed-zero rules.
- Rounded Q15 multiplication saturates on overflow. Dot products interpret
  both byte operands as signed and wrap the adjacent sums to 16 bits before
  accumulating into 32-bit lanes.

Run the standalone binary-module tests from the repository root with
`build/gyr test --locked lib/wasm/test_simd/tests`.
