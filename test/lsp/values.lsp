# gyr: lsp
# What gyr build cannot store, reported while the program is edited: the
# same checks as gyr check (test/values).
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
open text/tables.gyr
change text/tables.gyr "[inc, inc]" "[inc(1), inc(2)]"
change text/tables.gyr "Some(inc)" "Some(inc(3))"
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
