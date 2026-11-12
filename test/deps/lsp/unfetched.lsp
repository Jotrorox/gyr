# mote: lsp
# mote lsp never runs git (docs/deps.md §4): a git dependency that is not
# in the cache is a diagnostic at its entry in mote.toml. Run by
# test/deps.sh with MOTE_HOME pointing at an empty directory.
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}
{"jsonrpc":"2.0","method":"initialized","params":{}}
open proj/src/main.mt
close proj/src/main.mt
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
{"jsonrpc":"2.0","method":"exit"}
