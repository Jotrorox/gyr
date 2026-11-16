// mote: cparse -E --abi rv32
// --abi names the C ABI when no part's manifest says it: rv32 is the
// RISC-V psABI's ILP32.
#if defined(__riscv) && __riscv_xlen == 32
riscv32
#endif
__SIZEOF_INT__ __SIZEOF_LONG__ __SIZEOF_POINTER__ __SIZEOF_LONG_DOUBLE__ __INT32_TYPE__
