// mote: cparse -E --target rp2040
// What is predefined for a part: its ABI's macros and its arch's, from
// the manifest (docs/cparse.md §4.1). The RP2040 is ArmV6m.
#if defined(__arm__) && defined(__thumb__) && defined(__ARM_EABI__) && __ARM_ARCH == 6 && __ARM_ARCH_6M__
arm_v6m
#endif
#if !defined(__riscv) && !defined(__AVR__) && !defined(__ARM_ARCH_8M_MAIN__)
not_the_others
#endif
#ifdef __CHAR_UNSIGNED__
char_is_unsigned
#endif
__SIZEOF_INT__ __SIZEOF_LONG__ __SIZEOF_POINTER__ __SIZEOF_LONG_LONG__ __SIZEOF_LONG_DOUBLE__
__INT_MAX__ __LONG_MAX__ __INT32_TYPE__ __SIZE_TYPE__ __WCHAR_TYPE__
