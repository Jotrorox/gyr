# gyr: lsp
# A session over the project in proj/ (docs/lsp.md §7): diagnostics as
# main.gyr is edited and fixed, the four kinds of hover, and definitions.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"processId":null,"rootUri":"$DIR/proj","capabilities":{}}}
{"jsonrpc":"2.0","method":"initialized","params":{}}
{"jsonrpc":"2.0","id":"unopened","method":"workspace/symbol","params":{"query":"flash"}}
open proj/src/main.gyr
{"jsonrpc":"2.0","id":"hints","method":"textDocument/inlayHint","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"range":{"start":{"line":16,"character":0},"end":{"line":19,"character":0}}}}
{"jsonrpc":"2.0","id":"pins","method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":16,"character":26}}}
# the type of an expression: sum(r) + 1
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":19,"character":19}}}
# a register: its fields and reset value
{"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":20,"character":6}}}
# a pin: what claimed it
{"jsonrpc":"2.0","id":4,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":16,"character":25}}}
# a reference: its inferred root
{"jsonrpc":"2.0","id":5,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":18,"character":8}}}
# definitions: a function of this file, one of the module led, a register of the manifest
{"jsonrpc":"2.0","id":6,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":19,"character":13}}}
{"jsonrpc":"2.0","id":7,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":22,"character":13}}}
{"jsonrpc":"2.0","id":8,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":20,"character":4}}}
# an edit that breaks the program, then the one that fixes it
change proj/src/main.gyr "let n = sum(r) + 1" "let n = sum(r) + true"
change proj/src/main.gyr "let n = sum(r) + true" "let n = sum(r) + 1"
# Reuse the root CFG after a literal edit. A root error must rerun the
# reporting pass with live spans and leave hover correct after repair.
change proj/src/main.gyr "let n = sum(r) + 1" "let n = sum(r) + 2"
{"jsonrpc":"2.0","id":"warm","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":18,"character":8}}}
change proj/src/main.gyr "fn sum" "fn bad() -> &u8 { let x: u8 = 1\n &x }\nfn sum"
change proj/src/main.gyr "fn bad() -> &u8 { let x: u8 = 1\n &x }\nfn sum" "fn sum"
{"jsonrpc":"2.0","id":"repair","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/proj/src/main.gyr"},"position":{"line":18,"character":8}}}
{"jsonrpc":"2.0","id":9,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
