# mote: lsp
# A program outside any project (docs/lsp.md §4.1): util.mt, opened first,
# is checked on its own until main.mt is opened; main.mt's check loads it,
# so from then on main.mt's check covers it, and an edit of util.mt that
# breaks main.mt is reported in main.mt. Closing main.mt leaves util.mt to
# itself and clears main.mt's diagnostics.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open single/util/util.mt
open single/main.mt
change single/util/util.mt "pub fn twice" "pub fn double"
close single/main.mt
change single/util/util.mt "pub fn double" "pub fn twice"
# what util's check loaded: hover works in it on its own
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/util/util.mt"},"position":{"line":2,"character":29}}}
{"jsonrpc":"2.0","id":3,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
