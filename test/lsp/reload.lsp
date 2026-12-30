# gyr: lsp
# Importing a device selects the target family after the first load.
# Queries must address the second tree even though both files share a URI.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":1,"languageId":"gyr","text":"use hal.devices.rp2040\nfn twice(x: u8) -> u8 { x +% x }\n// original"}}}
# A family reload registers the file twice. Reusing the clean verdict
# must still rebuild a checked tree with the current source positions.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":2},"contentChanges":[{"range":{"start":{"line":2,"character":0},"end":{"line":2,"character":11}},"text":"// updated!"}]}}
{"jsonrpc":"2.0","id":2,"method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":1,"character":4}}}
{"jsonrpc":"2.0","id":4,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
