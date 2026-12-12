# gyr: lsp
# Positions in UTF-16 code units, LSP's default (docs/lsp.md §3): on the
# line of text/wide.gyr's error, é is one unit and 😀 two, so `true`, at
# byte 23, is at character 20.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{"general":{"positionEncodings":["utf-16"]}}}}
open text/wide.gyr
# The string and following token use the negotiated units too.
{"jsonrpc":"2.0","id":"tokens","method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"$DIR/text/wide.gyr"}}}
# on `true`
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/wide.gyr"},"position":{"line":9,"character":21}}}
# between the two units of 😀: the string
{"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/wide.gyr"},"position":{"line":9,"character":16}}}
# past the end of the line: its end, inside the loop's block
{"jsonrpc":"2.0","id":4,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/wide.gyr"},"position":{"line":9,"character":99}}}
# past the last line
{"jsonrpc":"2.0","id":5,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/text/wide.gyr"},"position":{"line":99,"character":0}}}
# an incremental change: `true` made 1, by its range
{"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"$DIR/text/wide.gyr","version":2},"contentChanges":[{"range":{"start":{"line":9,"character":20},"end":{"line":9,"character":24}},"text":"1"}]}}
{"jsonrpc":"2.0","id":6,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
