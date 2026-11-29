# gyr: lsp --target rp2040
# A Cortex-M part (docs/lsp.md §6): the RP2040's 32-bit registers from
# std/hal/devices/rp2040/regs.gyr, their fields and #[reset] values, and
# the manifest pass's access rules as diagnostics while editing.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open text/rp2040.gyr
# UART0_CR: 32 bits, sixteen fields, reset 0x300
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/rp2040.gyr"},"position":{"line":7,"character":6}}}
# the read-only field lock of PLL_SYS_CS (reset 0x1): the register, the field marked
{"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/rp2040.gyr"},"position":{"line":8,"character":22}}}
# a write of the read-only field: the error at once, then gone again
change text/rp2040.gyr "    uart_on()\n" "    uart_on()\n    PLL_SYS_CS.lock = 1\n"
change text/rp2040.gyr "    PLL_SYS_CS.lock = 1\n" ""
{"jsonrpc":"2.0","id":4,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
