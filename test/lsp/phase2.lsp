# gyr: lsp --target rp2350
# Phase 2's pieces on the RP2350 while editing (docs/lsp.md §6): a
# variable-mode enum, a PIO program and the full executor's Channel, Mutex
# and with_timeout check without a diagnostic; a wrong variant of the
# enum is one at its line, gone again when it is put back.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"initialized","params":{}}
open text/phase2.gyr
{"jsonrpc":"2.0","id":"variants","method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/text/phase2.gyr"},"position":{"line":54,"character":22}}}
change text/phase2.gyr "shapes.push(Shape.Dot)" "shapes.push(Shape.Square)"
change text/phase2.gyr "shapes.push(Shape.Square)" "shapes.push(Shape.Dot)"
close text/phase2.gyr
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
