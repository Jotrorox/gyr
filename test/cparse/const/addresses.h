// mote: cparse
// An integer constant cast to a pointer type is an address: the way
// vendor headers name their register blocks. It is recorded with its
// type; arithmetic on it is not a constant.
typedef struct { volatile unsigned ctrl; volatile unsigned status; } uart_hw_t;
#define UART0_BASE 0x40034000
#define UART1_BASE 0x40038000u
#define uart0_hw ((uart_hw_t *)UART0_BASE)
#define uart1_hw ((uart_hw_t *const)UART1_BASE)
#define RAW_PTR ((void *)0x20000000)
#define NULL_LIKE ((void *)0)
#define REG32 (*(volatile unsigned *)0x40000000)
#define PTR_AS_INT ((unsigned long)(void *)0x1000)
#define PTR_PLUS (uart0_hw + 1)
#define PTR_INDEX (&uart0_hw[1])
#define PTR_COMPARE (uart0_hw == uart1_hw)
#define FN_PTR ((void (*)(void))0x08000000)
