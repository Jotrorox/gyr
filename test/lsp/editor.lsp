# gyr: lsp
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":1,"languageId":"gyr","text":"struct Point { x: u8, y: u8 }\nfn add(a: u8, b: u8) -> u8 { a +% b }\nfn test(p: Point) -> u8 {\n    let val = add(p.x, 3)\n    let unused = val\n    val\n}\nfn other(val:u8)->u8{val}\n"}}}
{"jsonrpc":"2.0","id":2,"method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":3,"method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":3,"character":20}}}
{"jsonrpc":"2.0","id":4,"method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":5,"character":6}}}
{"jsonrpc":"2.0","id":5,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":3,"character":23}}}
{"jsonrpc":"2.0","id":6,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"context":{"includeDeclaration":true},"position":{"line":3,"character":20}}}
{"jsonrpc":"2.0","id":"field","method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":3,"character":20},"newName":"y"}}
{"jsonrpc":"2.0","id":7,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"answer","position":{"line":5,"character":5}}}
{"jsonrpc":"2.0","id":8,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"p","position":{"line":5,"character":5}}}
{"jsonrpc":"2.0","id":9,"method":"textDocument/inlayHint","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":0,"character":0},"end":{"line":9,"character":0}}}}
{"jsonrpc":"2.0","id":10,"method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":11,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":4,"character":8},"end":{"line":4,"character":14}},"context":{"diagnostics":[{"range":{"start":{"line":4,"character":8},"end":{"line":4,"character":14}},"message":"unused binding 'unused'","severity":2,"source":"gyr"}]}}}
{"jsonrpc":"2.0","id":12,"method":"textDocument/formatting","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"options":{"tabSize":4,"insertSpaces":true}}}
{"jsonrpc":"2.0","id":13,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"context":{"includeDeclaration":false},"position":{"line":5,"character":5}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":2},"contentChanges":[{"range":{"start":{"line":4,"character":8},"end":{"line":4,"character":8}},"text":"_"}]}}
{"jsonrpc":"2.0","id":14,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":4,"character":8},"end":{"line":4,"character":14}},"context":{"diagnostics":[{"range":{"start":{"line":4,"character":8},"end":{"line":4,"character":14}},"message":"unused binding 'unused'","severity":2,"source":"gyr"}]}}}
# Misspelled local with a single unambiguous correction.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":3},"contentChanges":[{"range":{"start":{"line":5,"character":4},"end":{"line":5,"character":7}},"text":"vla"}]}}
{"jsonrpc":"2.0","id":"typo","method":"textDocument/codeAction","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"range":{"start":{"line":5,"character":4},"end":{"line":5,"character":7}},"context":{"only":["quickfix"],"diagnostics":[{"range":{"start":{"line":5,"character":4},"end":{"line":5,"character":7}},"message":"'vla' is not defined","severity":1,"source":"gyr"}]}}}
{"jsonrpc":"2.0","id":15,"method":"shutdown","params":{}}
{"jsonrpc":"2.0","method":"exit","params":{}}
