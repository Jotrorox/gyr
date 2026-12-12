# Gyr language server

## 1. Starting the server

Configure your editor to run `gyr lsp` over standard input and output for
`.gyr` files. Use the same `--target` and `--std` options as `gyr check` if
the project needs them. For example, use `gyr lsp --target atmega328p` for a
standalone ATmega328P file. The editor example in `lib/gui/examples/code`
looks for the compiler at `$GYR` and then on `PATH`. It uses diagnostics,
hover, completion and go to definition. Other clients can use the full set
of server capabilities.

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
frontend for the open roots and publishes changed diagnostics by URI,
including errors in callers of an edited module. The server keeps up to
64 documents open. Synchronization is incremental, compilation is per root.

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
