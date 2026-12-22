# gyr: lsp
# #[reflect] functions (docs/concept.md): the server checks a copy per type,
# and answers with the function as it is written.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open text/reflect.gyr
# a call: its hover, its definition, every use of the function
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"position":{"line":20,"character":8}}}
{"jsonrpc":"2.0","id":3,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"position":{"line":20,"character":8}}}
{"jsonrpc":"2.0","id":4,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"context":{"includeDeclaration":true},"position":{"line":20,"character":8}}}
# a function used in the body, and its new name: each place once
{"jsonrpc":"2.0","id":5,"method":"textDocument/references","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"context":{"includeDeclaration":true},"position":{"line":6,"character":3}}}
{"jsonrpc":"2.0","id":6,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"newName":"scaled","position":{"line":6,"character":3}}}
# the function itself, from its body
{"jsonrpc":"2.0","id":7,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"newName":"sum_of","position":{"line":12,"character":86}}}
# a local of the body, which has one type in every copy, and one that has not
{"jsonrpc":"2.0","id":8,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"position":{"line":12,"character":79}}}
{"jsonrpc":"2.0","id":9,"method":"textDocument/definition","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"position":{"line":12,"character":79}}}
{"jsonrpc":"2.0","id":10,"method":"textDocument/rename","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"newName":"acc","position":{"line":12,"character":79}}}
{"jsonrpc":"2.0","id":"f","method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"position":{"line":12,"character":93}}}
{"jsonrpc":"2.0","id":11,"method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"}}}
{"jsonrpc":"2.0","id":12,"method":"workspace/symbol","params":{"query":"total"}}
{"jsonrpc":"2.0","id":13,"method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"}}}
{"jsonrpc":"2.0","id":14,"method":"textDocument/inlayHint","params":{"textDocument":{"uri":"$DIR/text/reflect.gyr"},"range":{"start":{"line":0,"character":0},"end":{"line":30,"character":0}}}}
# a field no copy can take: the error is in the body, the call beside it
change text/reflect.gyr "y: u8" "y: bool"
{"jsonrpc":"2.0","id":15,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
