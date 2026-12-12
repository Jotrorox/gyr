# gyr: lsp --target atmega328p
# Registers that reset to something other than 0 (docs/lsp.md §6), on the
# part --target names: the server checks with the command line's options.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open text/uart.gyr
{"jsonrpc":"2.0","id":"fields","method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":4,"character":17}}}
# UCSR0C: reset 0x06
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":9,"character":6}}}
# the field udre0 of UCSR0A (reset 0x20): the register, the field marked
{"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":4,"character":18}}}
# the function send, at its declaration and at a call
{"jsonrpc":"2.0","id":4,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":3,"character":4}}}
{"jsonrpc":"2.0","id":5,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":11,"character":9}}}
# its parameter, and a literal
{"jsonrpc":"2.0","id":6,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":5,"character":11}}}
{"jsonrpc":"2.0","id":7,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":11,"character":14}}}
# a keyword: nothing there
{"jsonrpc":"2.0","id":8,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/text/uart.gyr"},"position":{"line":10,"character":5}}}
{"jsonrpc":"2.0","id":9,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
