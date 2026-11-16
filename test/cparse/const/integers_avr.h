// mote: cparse --abi avr
// The same rule where int is 16 bits: 40000 is a long, 0xFFFF an
// unsigned int, 100000 a long, and int arithmetic wraps at 16 bits.
#define FITS_INT 32767
#define DEC_OVER_INT 32768
#define DEC_40000 40000
#define HEX_OVER_INT 0x8000
#define HEX_FFFF 0xFFFF
#define HEX_OVER_UINT 0x10000
#define DEC_100000 100000
#define U_40000 40000U
#define U_100000 100000U
#define LONG_MAX_LIKE 2147483647
#define OVER_LONG 2147483648
#define HEX_OVER_LONG 0x80000000
#define F_CPU 16000000UL
#define BAUD 9600
#define UBRR (F_CPU / 16 / BAUD - 1)
#define SHIFT_INT (1 << 14)
#define SHIFT_LONG (1L << 20)
#define MUL_UNSIGNED (300U * 300U)
#define PROMOTED ((unsigned char)200 + (unsigned char)100)
#define SIZE_INT sizeof(int)
#define SIZE_PTR sizeof(void *)
#define SIZE_LONG sizeof(long)
#define SIZE_DOUBLE sizeof(double)
