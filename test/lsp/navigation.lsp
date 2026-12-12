# gyr: lsp
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open single/main.gyr
# Module members, cross-file identity, and a call in an imported module.
{"jsonrpc":"2.0","id":2,"method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":10,"character":19}}}
{"jsonrpc":"2.0","id":3,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":10,"character":26}}}
{"jsonrpc":"2.0","id":4,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"context":{"includeDeclaration":true},"position":{"line":10,"character":21}}}
{"jsonrpc":"2.0","id":5,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"context":{"includeDeclaration":false},"position":{"line":10,"character":21}}}
{"jsonrpc":"2.0","id":6,"method":"textDocument/prepareRename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":10,"character":21}}}
{"jsonrpc":"2.0","id":7,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"double","position":{"line":10,"character":21}}}
{"jsonrpc":"2.0","id":8,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"newName":"fn","position":{"line":10,"character":21}}}
{"jsonrpc":"2.0","id":9,"method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"$DIR/single/main.gyr"}}}
{"jsonrpc":"2.0","id":10,"method":"workspace/symbol","params":{"query":"TwC"}}
# Completion after a bare dot, then signature help before the closing parenthesis.
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":2},"contentChanges":[{"range":{"start":{"line":10,"character":19},"end":{"line":10,"character":28}},"text":""}]}}
# The formatter leaves the incomplete source alone.
{"jsonrpc":"2.0","id":"format","method":"textDocument/formatting","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"options":{"tabSize":4,"insertSpaces":true}}}
{"jsonrpc":"2.0","id":11,"method":"textDocument/completion","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":10,"character":19}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":3},"contentChanges":[{"range":{"start":{"line":10,"character":19},"end":{"line":10,"character":19}},"text":"twice("}]}}
{"jsonrpc":"2.0","id":12,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":10,"character":25}}}
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/single/main.gyr","version":4},"contentChanges":[{"range":{"start":{"line":10,"character":25},"end":{"line":10,"character":25}},"text":"1)"},{"range":{"start":{"line":10,"character":25},"end":{"line":10,"character":26}},"text":"21"}]}}
{"jsonrpc":"2.0","id":13,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/single/main.gyr"},"position":{"line":10,"character":21}}}
{"jsonrpc":"2.0","id":14,"method":"shutdown","params":{}}
{"jsonrpc":"2.0","method":"exit","params":{}}
