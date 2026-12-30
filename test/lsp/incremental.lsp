# gyr: lsp --host macos-aarch64
# Function edits in one overlay. The first change alters an operator.
# The second changes both functions before any query needs a live tree.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":1,"languageId":"gyr","text":"fn scale(x: u8) -> u8 { x +% 1 }\nfn bias(y: u8) -> u8 { y +% 2 }\n"}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":2},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { x -% 1 }\nfn bias(y: u8) -> u8 { y +% 2 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":3},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { let n = x -% 3\n if n > 0 { n } else { 1 } }\nfn bias(y: u8) -> u8 { y -% 4 }\n"}]}}
{"jsonrpc":"2.0","id":"warm","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":2,"character":28}}}
{"jsonrpc":"2.0","id":"leaf-tokens","method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":"leaf-hints","method":"textDocument/inlayHint","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":0,"character":0},"end":{"line":6,"character":0}}}}
{"jsonrpc":"2.0","id":"new-local","method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":1,"character":12}}}
# A type error, its repair with a longer expression, and a query inside
# the added text. Changing the call graph must catch an arity error.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":4},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { x -% true }\nfn bias(y: u8) -> u8 { y -% 4 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":5},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { x -% 3 +% 10 }\nfn bias(y: u8) -> u8 { y -% 4 }\n"}]}}
{"jsonrpc":"2.0","id":"repair","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":0,"character":35}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":6},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { bias(x, 3) }\nfn bias(y: u8) -> u8 { y -% 4 }\n"}]}}
# A helper evaluated through another function in a constant initializer
# must invalidate the result even when only a number changes.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":7},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { bias(x) }\nfn bias(y: u8) -> u8 { y + 1 }\nconst TOTAL: u8 = scale(254)\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":8},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { bias(x) }\nfn bias(y: u8) -> u8 { y + 2 }\nconst TOTAL: u8 = scale(254)\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":9},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { bias(x) }\nfn bias(y: u8) -> u8 { y + 1 }\nconst TOTAL: u8 = scale(254)\n"}]}}
# An ordinary store also works in a body with a reference parameter.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":10},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = 0.20 }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":11},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = 0.215 }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
{"jsonrpc":"2.0","id":"store-tokens","method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":"shifted-local","method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":3,"character":11}}}
{"jsonrpc":"2.0","id":"store-hints","method":"textDocument/inlayHint","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":0,"character":0},"end":{"line":6,"character":0}}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":12},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = true }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":13},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = 0.22 }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
# A runtime constant and static initializer. Hover must use the current value.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":14},"contentChanges":[{"text":"const LIMIT: u8 = 1\nstatic var LIVE: u8 = 3\nfn main() -> u8 { LIMIT }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":15},"contentChanges":[{"text":"const LIMIT: u8 = 22\nstatic var LIVE: u8 = 44\nfn main() -> u8 { LIMIT }\n"}]}}
{"jsonrpc":"2.0","id":"constant","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":2,"character":19}}}
{"jsonrpc":"2.0","id":"bindings-tokens","method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":"bindings-hints","method":"textDocument/inlayHint","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":0,"character":0},"end":{"line":6,"character":0}}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":16},"contentChanges":[{"text":"const LIMIT: u8 = 1\nstatic var LIVE: u8 = 3\nfn main() -> u8 { LIMIT }\n"}]}}
{"jsonrpc":"2.0","id":"restored","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":0,"character":7}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":17},"contentChanges":[{"text":"const LIMIT: u8 = 1\nstatic var LIVE: u8 = 999\nfn main() -> u8 { LIMIT }\n"}]}}
# Changes to a value used at compile time require fresh diagnostics.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":18},"contentChanges":[{"text":"const LIMIT: u8 = 2\nconst TOTAL: u8 = LIMIT + 253\nfn main() -> u8 { TOTAL }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":19},"contentChanges":[{"text":"const LIMIT: u8 = 3\nconst TOTAL: u8 = LIMIT + 253\nfn main() -> u8 { TOTAL }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":20},"contentChanges":[{"text":"const LIMIT: u8 = 2\nconst TOTAL: u8 = LIMIT + 253\nfn main() -> u8 { TOTAL }\n"}]}}
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
