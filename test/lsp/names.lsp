# gyr: lsp
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":1,"languageId":"gyr","text":"use util.twice as twice_it\n\nstruct Pair { left: u8, right: u8 }\nfn add(a: u8, b: u8) -> u8 { a +% b }\nfn f(x: u8) -> u8 {\n    let pair = Pair { left: x, right: twice_it(x) }\n    add(add(pair.left, 1), b = pair.right)\n}\n"}}}
# The import path changes when the function is renamed. Its explicit alias stays.
{"jsonrpc":"2.0","id":2,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"double","position":{"line":0,"character":10}}}
{"jsonrpc":"2.0","id":3,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"context":{"includeDeclaration":true},"position":{"line":0,"character":10}}}
{"jsonrpc":"2.0","id":4,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"first","position":{"line":2,"character":14}}}
{"jsonrpc":"2.0","id":5,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"other","position":{"line":3,"character":14}}}
{"jsonrpc":"2.0","id":6,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":6,"character":27}}}
{"jsonrpc":"2.0","id":7,"method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":6,"character":38}}}
{"jsonrpc":"2.0","id":8,"method":"textDocument/prepareRename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":3,"character":11}}}
{"jsonrpc":"2.0","id":9,"method":"textDocument/formatting","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"options":{"tabSize":4,"insertSpaces":true}}}
{"jsonrpc":"2.0","id":10,"method":"shutdown","params":{}}
{"jsonrpc":"2.0","method":"exit","params":{}}
