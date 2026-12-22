# Gyr language server

## 1. Starting the server

Configure your editor to run `gyr lsp` over standard input and output for
`.gyr` files. Use the same `--target` and `--std` options as `gyr check` if
the project needs them. For example, use `gyr lsp --target atmega328p` for a
standalone ATmega328P file. The editor example in `examples/code`
looks for the compiler at `$GYR` and then on `PATH`. It keeps the active server's
open tabs synchronized, including unsaved edits in inactive tabs. It sends
incremental changes when the server supports them. Switching between Gyr
and C-family files switches between Gyr and clangd.

In the editor, use F12 for definition, Shift-F12 for references, F2 for
rename, Cmd-I for hover and Ctrl-Space for completion. Type `(` or `,` to
see the current parameter, or press Cmd-Shift-Space. On a diagnostic,
Cmd-. requests a quick fix and shows the proposed change before applying it.
Use Cmd-Shift-O to search the current file's symbols and Cmd-Alt-T to
search the workspace. The same searches are available with the `@` and `#`
prefixes in Quick Open. Use the arrow keys to select a result and press
Return to jump.

The command palette toggles semantic highlighting, inlay hints and sticky
headers. Gyr hints appear at the end of the source line so that the text's
column positions are preserved. The sticky header uses a local scan for
top-level declarations and works while a file has syntax errors. These
three settings persist across sessions.

## 2. Transport

The server reads Content-Length framed JSON-RPC messages. Each connection
starts with `initialize` and ends with `shutdown` followed by `exit`.
Only local file URIs participate in compiler checks.

## 3. Positions and edits

The server chooses UTF-8 positions when offered and UTF-16 otherwise.
It accepts incremental ranges and whole-buffer replacements. Changes in a
single notification apply in order, and the compiler checks the final text.
Formatting returns a whole-document edit using the same round-trip checks
as `gyr fmt`. A clean file or one with a syntax error gets no edits.

## 4. Projects and diagnostics

### 4.1. Project roots

For files under a project's `src/`, the server checks `src/main.gyr` when
present. Standalone files are roots until a check of another open file
loads them. Every open buffer overrides the file on disk. A change runs the
same checks as `gyr check` for the open roots, including lowering when the
target and entry point are known. It publishes changed diagnostics by URI,
including errors in callers of an edited module. The server keeps up to
64 documents open. Synchronization is incremental, compilation is per root.

For a [reflective function](concept.md#compile-time-reflection), diagnostics
can point to both a statement in the generic body and a call that selects
its types. References and rename use source locations, so an unrolled field
loop contributes each use once. Hover can show a local's concrete type when
the checked copies agree.

### 4.2. Quick fixes

Request code actions with the published diagnostics in the request context.
Unused bindings can be marked intentional. An undefined identifier gets a
spelling correction if exactly one visible name differs by one insertion,
deletion, substitution or transposition. The client applies the returned edits.

## 5. Navigation and editing

- Hover shows declarations or inferred expression types. Definition follows
  resolved names into imported modules and the standard library.
- Completion suggests visible names and keywords. A dot requests members of
  a module, struct, enum or register. Signature help tracks the active
  argument of a function call, ignoring commas inside nested expressions.
  For a dangling dot or open parenthesis the server can check a temporary
  repaired buffer. Other syntax errors can still prevent resolution.
- References and rename use declaration identity within the checked program.
  Rename returns edits grouped by file. It checks for name conflicts, skips
  uses through explicit aliases, and excludes builtins, module names and
  standard library declarations. Review public API changes for consumers
  outside that program.
- Document symbols provide a flat outline with container names. Workspace
  symbol search matches a case-insensitive subsequence across the project
  at `rootUri` and open roots, including their loaded nonstandard modules.
  Files outside those import graphs need to be opened to participate.
- Full semantic tokens combine lexer tokens with resolved symbol kinds,
  declarations and read-only modifiers. Inlay hints show inferred local
  types, reference roots and argument names in the requested range.

## 6. Target information

Pin hover and hints identify ports, bits and claims. Register hover includes
field access and reset values. The target's public device names participate
in completion.

## 7. Protocol tests

Run `./test/run.sh lsp deps` for the scripted editor sessions and dependency
checks. See `test/lsp.sh` for the transcript format.

## 8. Performance

Run `bench/lsp.sh` to measure repeated full replacements of a generated
2,000-line file. The benchmark measures frontend checks and throughput.
It does not measure workspace search or interactive request latency.
