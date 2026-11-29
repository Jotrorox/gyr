# gyr: lsp
# Diagnostics across the files of a project (docs/lsp.md §4): an edit of
# the module led breaks main.gyr, whose diagnostics go to main.gyr's URI; an
# error in led.gyr goes to its own; fixing them clears both.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"initialized","params":{}}
open proj/src/led/led.gyr
open proj/src/main.gyr
change proj/src/led/led.gyr "o.toggle()" "o.toggle(1)"
change proj/src/led/led.gyr "o.toggle(1)" "o.toggle()"
change proj/src/led/led.gyr "pub fn flash" "pub fn blink"
change proj/src/led/led.gyr "pub fn blink" "pub fn flash"
# a syntax error, and its fix
change proj/src/main.gyr "let r = &samples" "let r = &samples)"
change proj/src/main.gyr "let r = &samples)" "let r = &samples"
close proj/src/main.gyr
close proj/src/led/led.gyr
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
