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
64 documents open.

The server discovers the files of each root after an edit, including new
siblings and changes to imported modules on disk. Within the session it
reuses parsed files with identical bytes and root inference summaries whose
control flow, reference operations and callee summaries still match. It
binds names against the current program. An error in root inference runs
the analysis again to report it at the current source locations.

For a previously clean root, the server can also reuse the diagnostic
result when the loaded inputs match. Replacing a whole-line `//` comment
with another of the same byte length preserves source positions and keeps
that result valid. Checks with warnings, errors,
compile-time file reads or additional inputs discovered after loading
do not qualify.

For edits inside one or more functions, the server can keep the last clean
program and resolve, type check and lower just the edited functions. It
compares each edit with that program, so a sequence of edits to different
functions includes every body that still differs. This works for scalar
calculations with local variables and branches, and for changes to literal
values stored in larger functions. For example, changing a UI field from
`0.20` to `0.25` can leave all the other functions untouched.

The server can also recheck a literal initializer of an explicitly typed
scalar constant or static. It checks the new value against the declared
type. For constants, it verifies that all uses are simple runtime reads.
A use in an array length or another initializer triggers a full check.

Semantic tokens, hover, inlay hints and navigation can use the edited
tree until the next change. New locals have their own declarations, while
references from other functions keep the identity of the edited function.
When a literal or function body changes length, the server adjusts the
locations of later declarations and references. If it cannot map all
locations, it can reuse diagnostics and obtain a fresh tree on demand.

The server checks the module graph and source inputs again on each edit.
It runs the full check when a signature or call changes, the edited file
supplied a function evaluated at compile time, or a new value could change
a whole-program diagnostic such as a `#[checkfree]` violation. It also
repeats the full check if a local check reports an error or warning, so
diagnostic locations and related notes come from the current program.

These caches are bounded and live only for the session. Use
`gyr lsp --no-cache` to disable reuse. With `--profile`, each check reports
its time, peak memory, syntax and root summary hits, and either the number
of functions and bindings rechecked, `reused` for a clean result or
`checked` for a full check. Each `lsp: message` line times one request
or notification, including any checks it triggered.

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
Run `bench/lsp-projects.sh` for range edits in the Code and Studio projects.
It reports opening time and separate medians for comment and function body
edits. Each edit includes diagnostics, full semantic tokens, hover and
inlay hints. The benchmark checks the responses, verifies that body edits
recheck just one function and that queries trigger no extra checks, and
confirms that a type error appears and clears after repair.
Set `GYR` to use an existing compiler and `EDITS` to change the number of
edits per kind.
