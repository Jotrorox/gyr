# mote: lsp
# The protocol around the features (docs/lsp.md §1, §2): what comes before
# initialize, unknown methods, malformed messages and frames, shutdown and
# exit.
# before initialize: an error for a request, nothing for a notification
{"jsonrpc":"2.0","id":1,"method":"textDocument/hover","params":{}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{}}
{"jsonrpc":"2.0","id":2,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","id":3,"method":"initialize","params":{"capabilities":{}}}
# a request the server does not implement: null; a $/ request: not found
{"jsonrpc":"2.0","id":"four","method":"textDocument/completion","params":{}}
{"jsonrpc":"2.0","id":5,"method":"$/unknown","params":{}}
# notifications it does not know: nothing
{"jsonrpc":"2.0","method":"$/cancelRequest","params":{"id":5}}
{"jsonrpc":"2.0","method":"workspace/didChangeConfiguration","params":{}}
# a response from the client: nothing
{"jsonrpc":"2.0","id":99,"result":null}
# malformed: not JSON, not an object, a bad id, no method, bad params
{"jsonrpc":"2.0","id":6,"method":
[1,2,3]
{"jsonrpc":"2.0","id":[7],"method":"shutdown"}
{"jsonrpc":"2.0","id":8}
{"jsonrpc":"2.0","id":9,"method":"textDocument/hover","params":{"position":{"line":-1}}}
{"jsonrpc":"2.0","id":10,"method":"textDocument/definition","params":{}}
# JSON the reader refuses: a lone surrogate, bad UTF-8 (a lead byte without
# its continuation, an encoded surrogate), nesting too deep
{"jsonrpc":"2.0","id":11,"method":"x","params":"\ud800"}
frame {"jsonrpc":"2.0","id":12,"method":"\xc3\x28"}
frame {"jsonrpc":"2.0","id":13,"method":"\xed\xa0\x80"}
[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]
# and what it takes: escapes and a surrogate pair, UTF-8 as it is (an unknown method: null)
{"jsonrpc":"2.0","id":14,"method":"\u00e9 \ud83d\ude00 \" \\ \/ \b\f\n\r\t","params":[1.5e3,-0,true,false,null,{}]}
frame {"jsonrpc":"2.0","id":15,"method":"\xc3\xa9\xf0\x9f\x98\x80"}
# frames: no Content-Length, then a length that is not a number
bytes Content-Type: x\r\n\r\n
bytes Content-Length: ten\r\n\r\n
# a header line over 1 024 bytes (LSP_MAX_HEADER): refused, its body skipped
bytes X-Long: xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\r\nContent-Length: 9\r\n\r\n{"id":20}
# a document that is not open, one with no file: URI
{"jsonrpc":"2.0","id":16,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/nowhere.mt"},"position":{"line":0,"character":0}}}
{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"untitled:1","languageId":"mote","version":1,"text":"fn main( {"}}}
{"jsonrpc":"2.0","id":17,"method":"textDocument/hover","params":{"textDocument":{"uri":"untitled:1"},"position":{"line":0,"character":0}}}
{"jsonrpc":"2.0","id":18,"method":"shutdown"}
{"jsonrpc":"2.0","id":19,"method":"textDocument/hover","params":{}}
{"jsonrpc":"2.0","method":"exit"}
