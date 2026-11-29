# gyr: lsp
# A program outside any project (docs/lsp.md §4.1): util.gyr, opened first,
# is checked on its own until main.gyr is opened; main.gyr's check loads it,
# so from then on main.gyr's check covers it, and an edit of util.gyr that
# breaks main.gyr is reported in main.gyr. Closing main.gyr leaves util.gyr to
# itself and clears main.gyr's diagnostics.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open single/util/util.gyr
open single/main.gyr
change single/util/util.gyr "pub fn twice" "pub fn double"
close single/main.gyr
change single/util/util.gyr "pub fn double" "pub fn twice"
# what util's check loaded: hover works in it on its own
{"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"$DIR/single/util/util.gyr"},"position":{"line":2,"character":29}}}
{"jsonrpc":"2.0","id":3,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
