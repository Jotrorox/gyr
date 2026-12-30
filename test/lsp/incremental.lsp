# gyr: lsp --host macos-aarch64
# Function edits in one overlay. The first change alters an operator.
# The second changes both functions before any query needs a live tree.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":1,"languageId":"gyr","text":"fn scale(x: u8) -> u8 { x +% 1 }\nfn bias(y: u8) -> u8 { y +% 2 }\n"}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":2},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { x -% 1 }\nfn bias(y: u8) -> u8 { y +% 2 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":3},"contentChanges":[{"text":"fn scale(x: u8) -> u8 { let n = x -% 3\n if n > 0 { n } else { 1 } }\nfn bias(y: u8) -> u8 { y -% 4 }\n"}]}}
{"jsonrpc":"2.0","id":"warm","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":2,"character":28}}}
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
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":11},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = 0.21 }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":12},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = true }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":13},"contentChanges":[{"text":"struct Tint { alpha: f32 }\nfn fade(t: &mut Tint) { t.alpha = 0.22 }\nfn main() -> u8 { var t = Tint { alpha: 0.1 }\n fade(&mut t)\n 0 }\n"}]}}
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
