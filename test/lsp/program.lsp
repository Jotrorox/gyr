# gyr: lsp
# A program body is parsed by std.program at compile time (docs/program.md
# §8): an error there is a diagnostic at the body's own line and column
# (`2.mhz()` on the file's line 9: line 8, character 13, counted from 0),
# and fixing it clears it.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"initialized","params":{}}
open text/program.gyr
change text/program.gyr "wait 2\n        led = 0" "wait 2.mhz()\n        led = 0"
change text/program.gyr "wait 2.mhz()" "wait 2"
close text/program.gyr
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
