# mote: lsp
# Diagnostics across the files of a project (docs/lsp.md §4): an edit of
# the module led breaks main.mt, whose diagnostics go to main.mt's URI; an
# error in led.mt goes to its own; fixing them clears both.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"initialized","params":{}}
open proj/src/led/led.mt
open proj/src/main.mt
change proj/src/led/led.mt "o.toggle()" "o.toggle(1)"
change proj/src/led/led.mt "o.toggle(1)" "o.toggle()"
change proj/src/led/led.mt "pub fn flash" "pub fn blink"
change proj/src/led/led.mt "pub fn blink" "pub fn flash"
# a syntax error, and its fix
change proj/src/main.mt "let r = &samples" "let r = &samples)"
change proj/src/main.mt "let r = &samples)" "let r = &samples"
close proj/src/main.mt
close proj/src/led/led.mt
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
