// mote: cparse -E --target attiny85
// The ATtiny85 is Avr25: int is 16 bits, a pointer two bytes, char signed.
#if defined(__AVR__) && __AVR_ARCH__ == 25
avr25
#endif
#ifndef __CHAR_UNSIGNED__
char_is_signed
#endif
__SIZEOF_INT__ __SIZEOF_LONG__ __SIZEOF_POINTER__ __SIZEOF_LONG_LONG__ __SIZEOF_DOUBLE__
__INT_MAX__ __LONG_MAX__ __INT16_TYPE__ __INT32_TYPE__ __SIZE_TYPE__
#if 32767 + 1 > 0
if_arithmetic_is_intmax_whatever_int_is
#endif
