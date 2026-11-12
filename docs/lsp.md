# mote lsp — the specification of the language server of task 46

This file is the spec of `src/lsp.c` (the server) and `src/json.c` (its
JSON reader and writer), Phase 2 task 46. The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

`mote lsp [--target NAME] [--std DIR] [--profile]` speaks the Language
Server Protocol on stdin and stdout. It does four things: it re-runs
`mote check` (docs/tools.md §3) on the open buffers after every change
and publishes the diagnostics, and it answers `initialize`, hover and
definition. Everything else is `null`. The point is that errors appear
as you type; the plan's "the single biggest thing that makes people write
drivers". `--target` and `--std` mean what they mean for `mote check` and
apply to every check; `--profile` writes one line per check on stderr
(§8). It takes no files.

## 1. The protocol

**Transport.** Messages are framed as LSP frames them: header lines
ending in `\r\n` (a bare `\n` is accepted), `Content-Length: N` among
them (the name in any case; `Content-Type` and any other header ignored),
an empty line, then `N` bytes of JSON. Blank lines between messages are
skipped. The server writes `Content-Length: N\r\n\r\n` and the body, one
message per `fflush`. Nothing else is ever written to stdout; stderr has
`--profile`'s lines and nothing else.

**Lifecycle.**

| message | before `initialize` | after it | after `shutdown` |
|---|---|---|---|
| `initialize` (request) | the capabilities | error −32600 `initialize was already called` | the same |
| any other request | error −32002 `the server is not initialized` | handled | error −32600 `the server is shut down` |
| `exit` (notification) | exit 1 | exit 1 | exit 0 |
| any other notification | dropped | handled | dropped |

The end of stdin is an `exit`: 0 after `shutdown`, else 1.

**Requests.**

| method | result |
|---|---|
| `initialize` | `capabilities`: `positionEncoding` (§3), `textDocumentSync` `{openClose: true, change: 1}` (full: every `didChange` carries the whole text), `hoverProvider` and `definitionProvider` `true`; `serverInfo` `{name: "mote"}` |
| `shutdown` | `null` |
| `textDocument/hover` | §6 |
| `textDocument/definition` | §5 |
| a method starting with `$/` | error −32601 `method not found` (the protocol lets a server refuse those) |
| anything else | `null` |

A hover or definition without `textDocument.uri` or with a position that
is not two non-negative integers is error −32602 (`hover needs
textDocument.uri and a position`). `null` for everything else is the
plan's rule; it is a valid result of every request a client sends a
server that announced none of their capabilities.

**Notifications.** `textDocument/didOpen`, `didChange` and `didClose`
change the set of open documents (§4) and run the checks; `initialized`,
`didSave`, `$/cancelRequest`, `$/setTrace` and every other notification
are dropped. A `didChange` change with a `range` is applied to the buffer
as an edit (a client may send one although the server asked for full
sync); without one it replaces the text.

**Malformed messages** never stop the server. A frame without
`Content-Length`, with one that is not a number, or with a header line
longer than `LSP_MAX_HEADER` = 1 024 bytes is answered with error −32700
and `id: null` and skipped (with its body, when its length is known); a
body that is not JSON (§2) likewise. A body that is JSON but no object,
or whose `id` is neither an integer nor a string, is −32600 with `id:
null`; a request without `method` is −32600 with its id. A message with
an `id` and a `result` or `error` but no `method` is a response, and
dropped (the server sends no requests).

## 2. JSON

`src/json.c` is RFC 8259 and nothing more. The reader parses one text
into an arena (freed after each message); the writer appends to a
growing buffer and puts in the commas itself.

- **Bounded.** Arrays and objects nest at most `JSON_MAX_DEPTH` = 64
  deep (`nesting deeper than 64 (JSON_MAX_DEPTH) at byte N`), which also
  bounds the reader's recursion; a message is at most `JSON_MAX_BYTES` =
  16 MiB (`a message of N bytes is over the limit of 16777216
  (JSON_MAX_BYTES)`: its body is read and dropped, and the next frame is
  read).
- **UTF-8.** Raw bytes in strings must be well-formed UTF-8: no overlong
  form, no encoded surrogate, nothing above U+10FFFF (`invalid UTF-8 in
  a string at byte N`), and no control character below 0x20 unescaped
  (`control character in a string`). `\uXXXX`
  escapes are decoded to UTF-8, a surrogate pair to its one code point; a
  lone surrogate is an error (`lone high surrogate in a \u escape`).
- **Numbers** follow the grammar; one written without fraction or
  exponent that fits `int64` is also an integer, which is what ids,
  versions and positions must be.
- **Errors** name what and the byte offset; the server answers them with
  −32700 `parse error: …`.
- **The writer** escapes `"`, `\` and control characters, writes other
  UTF-8 as it is and an invalid byte as U+FFFD, so what it writes is
  always valid JSON whatever the source files hold.

Duplicate keys are kept; a lookup finds the first.

## 3. Positions

LSP positions are a 0-based line and a character offset in that line. The
unit is the one `initialize` agrees: UTF-8 bytes when the client lists
`"utf-8"` in `capabilities.general.positionEncodings`, else UTF-16 code
units, the protocol's default; `positionEncoding` in the result says
which. In UTF-16 a code point above U+FFFF counts two, every other one;
an invalid byte of the buffer counts as one code point of one unit.

From a position to a byte offset: a line past the last is the end of the
text; a character past the end of its line is the line's end (before a
`\r\n`); a character inside a code point (between the two units of a
surrogate pair, or inside a UTF-8 sequence) is that code point's start.
From a byte offset (a span of a diagnostic, a hovered node, a
definition) to a position: its line, and the units of the line before it.
`test/lsp/utf16.lsp` and `utf8.lsp` run one buffer with é (2 bytes, 1
unit) and 😀 (4 bytes, 2 units) before an error on its line.

## 4. Checks

A check is `mote check` of one root file: `driver_front_end()` in
`src/driver.c`, the front end `cmd_check` runs, without its dumps, with
the command line's `--target` and `--std`, and with `no_lock` set, so a
check writes no `mote.lock` (docs/comptime.md) and never runs git: a git
dependency not in the cache is a diagnostic at its entry in `mote.toml`
(docs/deps.md §4). Around it:

- **The overlay.** `diag_set_reader()` (src/diag.h) makes
  `diag_load_file()` ask the server first: a file whose canonical path
  (`realpath`, or the absolute path when it does not exist) is that of an
  open document is read from the buffer, whoever loads it: the root, a
  module the root imports, a sibling in a project's `src/`. Only `.mt`
  files are overlaid: `mote.toml` and the files comptime reads come from
  disk. A module is the `.mt` files on disk in its directory, so a buffer
  of a file that does not exist yet is checked only as a root.
- **The sink.** `diag_set_sink()` sends every error, warning and note to
  the server instead of stderr, with its span; the counting and the cap of
  `DIAG_MAX_ERRORS` = 20 errors are `mote check`'s.
- **Re-runnable.** Each check starts with `diag_reset()` and the last
  program freed (`program_free`, `types_reset`); what the server keeps of
  a check lives in two arenas, one freed at the next check (the program's
  files and inferred roots, §6) and one at the next change (the
  diagnostics). The front end has no other state that outlives a check:
  the string table is the program's, the type table is reset, the
  resolver's and the root pass's statics are rewritten by every run. The
  program of the last check stays alive for hover and definition.

Checks run after every `didOpen`, `didChange` and `didClose`, at once and
for every root (§4.1); there is no debouncing and no incremental
checking, because a whole check of a 2 000-line file is a few
milliseconds (§8).

### 4.1 Roots

Each open document with a `file:` URI is checked under one root:

1. in a project, the project's `src/main.mt`: the document's directory or
   one above it holds a `mote.toml` and a `src/main.mt`, and the document
   is under that `src/` (what `mote check` of the project checks, every
   `.mt` of `src/` and the modules they use);
2. else, if the last check of another open document's root loaded this
   document (it imports it), that root: the document's *cover*;
3. else the document itself.

A round checks every distinct root once: project roots first, then the
documents that are their own root, in the order they were opened; such a
document is not checked when a check before it in the round loaded it.
When a check of the round loads an open document that was checked as its
own root, that document gets the check's root as its cover and the round
is run again, once, so `test/lsp/imports.lsp`'s util.mt, opened before
the main.mt that imports it, is checked under main.mt from the moment
main.mt is opened. A document with another URI scheme (`untitled:`) is
kept but not checked.

### 4.2 Diagnostics

Every error and warning of a round is one LSP diagnostic (`severity` 1
or 2, `source` `"mote"`, the message as `mote check` prints it, its span
as the range) at the URI of its file: the open document's URI as the
client sent it, else `file://` and the canonical path with every byte but
`A–Z a–z 0–9 - . _ ~ /` percent-encoded. So an edit of a module that
breaks its importer is reported in the importer, and an error in a
library file at that file. A note goes into the `relatedInformation` of
the diagnostic before it. An error without a location (`no device
manifest for target …`) is reported at the start of the root.

After a round the server publishes `textDocument/publishDiagnostics` for
every URI whose list differs from what it last published there: each
URI's diagnostics in report order, each once (two roots may load one
file). A URI that had diagnostics and has none now gets `[]` once; a
document just opened that is clean gets `[]` once, so a client knows it
was checked. Closing a document runs a round without it, which clears
what only it caused.

## 5. Definition

The node at the position (§6) names a declaration: the location of its
name (`decl.sp`), in whatever file declares it, a library or a device
manifest included; through a `use` binding, the item it imports; for a
module, the start of its first file. A builtin, a plain expression, a
keyword or nothing is `null`. Struct fields and methods selected with
`.` are not resolved to a declaration by the front end, and are `null`.

## 6. Hover

**The node at a position.** The tree of the hovered file in the live
program (the last check's, re-checked first under the document's root
when that one did not load the file) is searched for the smallest span
around the offset among: a declared name (`node.nsp` of an item,
parameter, field or binding with a decl), a name that refers to
something (an identifier or `a.b` with a decl), and an expression or
type with a type. A tie goes to the one with a decl. The hover's `range`
is that span; its `contents` are Markdown.

**What it says.**

| at | contents |
|---|---|
| a register (a `reg` decl) | its declaration line `reg NAME @0xADDR: uN` (the address from the manifest, when the check got that far), one line per field (name, `bit N` or `bits L..H`, its access, or `reserved` for `_`), and `reset value 0xVV` (docs/manifest.md §15) |
| a field of a register (`UCSR0A.udre0`) | the register's, the field marked `<-` |
| a pin (a `hal.device.Pin` constant) | its declaration, `port B, bit 1`, and what claimed it: `claimed by `out`, a call of led.claim at main.mt:17:25` (the binding, the `#[claim]` function, where, from `manifest.claims`, docs/manifest.md §7), or `not claimed by the program` |
| a local, parameter, static or const whose type holds a reference | its declaration line and `root: …`, its inferred root (docs/roots.md §1): for a local, every root the root pass found it holding where it is bound or assigned, as its messages name them (`local 'samples'`, `static 'BUS'`, `the target of parameter 'p'`, `(interior)` after an interior one); for a parameter, `the target of parameter 'p' (the caller's)`; for a static or const, `a static` |
| any other declaration or name | its declaration line: `fn name(a: u8) -> u16`, `let x: T` / `var x: T`, `x: T  // parameter`, `const X: T = V`, `static X: T`, `struct S  // 4 bytes, align 1`, `module hal.gpio`, … |
| any other expression | its type |

The roots come from `roots_observe()` (src/roots.h): the root pass, in
its reporting round, tells the server what each reference-holding local
holds at each binding and each assignment; the server keeps the union
per local. When the check stopped before root inference (an earlier
stage reported errors), a local says `root: not inferred (the program has
errors before root inference)`; when it stopped before the manifest
check, a pin says `not known: the program does not get as far as the
manifest check`.

## 7. Tests

`test/lsp/*.lsp` are scripted sessions, run by `test/lsp.sh` (a job of
`test/run.sh`): a script of messages in, the messages that come back
compared with its `.expected`. The first line is `# mote: lsp [ARGS]`;
then one per line `open FILE` (a `didOpen` of FILE beside the script,
its text from disk), `change FILE "OLD" "NEW"` (a full `didChange`: the
current text with the first OLD made NEW), `close FILE`, `bytes TEXT`
(raw, unframed: broken frames), `frame TEXT` (framed, with `\xHH`
escapes: bytes JSON cannot spell), or a JSON message, framed by the
runner, with `$DIR` for `file://` and the script's directory. The output
is one message per line, with `$DIR` and `$STD` (the standard library)
in place of the paths, then `--- exit N`; `UPDATE=1` rewrites it. The
runner checks every frame's `Content-Length`.

| session | covers |
|---|---|
| `session.lsp` | the four hovers (an expression's type, a register, a pin and what claimed it, a reference and its root), three definitions (in the file, in another module, in the device manifest), a type error appearing and clearing |
| `files.lsp` | diagnostics across a project's files: an error of led.mt at led.mt, an edit of led.mt that breaks main.mt at main.mt, a syntax error, both cleared, close |
| `imports.lsp` | §4.1's covers outside a project, and closing the importer |
| `regs.lsp` | `--target`, reset values other than 0, a register field, functions, parameters, literals, nothing at a keyword |
| `rp2040.lsp` | a Cortex-M part: a 32-bit register with sixteen fields and its reset value (`UART0_CR`, 0x00000300), a read-only field marked (`PLL_SYS_CS.lock`), the write of it as a diagnostic while editing, and gone again |
| `phase2.lsp` | the RP2350 (`--target rp2350`, the full executor its default): a variable-mode enum (`[Shape..; ..8]`), a PIO `program` and exec.full's `Channel`, `Mutex` and `with_timeout` in `text/phase2.mt` give no diagnostic; a variant the enum lacks is one at its line, and gone again |
| `utf16.lsp`, `utf8.lsp` | §3 in both encodings, an incremental change by range |
| `protocol.lsp` | §1 and §2: the lifecycle, unknown and `$/` methods, every malformed message and frame |

The programs they open (`proj/`, `single/`, `text/`) are golden `mote
check` cases themselves, so the errors the sessions show are the ones
`mote check` reports. `CMD=lsp test/fuzz_lex.sh` fuzzes the reader and
the message loop under the sanitizers with mutations of the sessions'
framed input (`test/lsp.sh --frames CASE`); CI runs it with the other
fuzzers. The suite under `DEBUG=1` runs every session under ASan (and
LSan on Linux), a check per change.

## 8. Speed

The plan: "100 edits per second of a 2 000-line file without exceeding 50
ms per check". `bench/lsp.sh` generates a program of exactly 2 000 lines
(functions that each call the one before), opens it and sends 100 full
`didChange` edits back to back, then `shutdown` and `exit`; the server
runs with `--profile`, which writes `lsp: check N of FILE: T ms, peak RSS
K KB` per check. Five sessions; it reports the median check, the slowest
check of all five, the edits per second of the median session (wall
clock, startup and JSON included) and the growth of the peak RSS from
the 11th check to the last in the median session, and fails when a check
is over 50 ms (`LIMIT_MS`), the rate is under 100 edits per second or the
RSS grew more than 2 048 KB (`RSS_KB`: a leaked program is megabytes per
check, a leaked edit 40 KB). The CI job `lsp-speed` runs it; `UPDATE=1
bench/lsp.sh` writes `bench/lsp.txt`. The numbers there: a check is 3 to
5 ms on the development machine, the slowest a ninth of the limit, over
200 edits per second, and the RSS does not grow. Nothing incremental was needed.

## 9. Limits

| limit | value | when it is hit |
|---|---|---|
| `LSP_MAX_DOCS` | 64 open documents | the next `didOpen` is not kept; `window/showMessage` says so, naming the limit |
| `LSP_MAX_HEADER` | 1 024 bytes per header line | the frame is refused (§1) |
| `JSON_MAX_BYTES` | 16 MiB per message | the message is refused (§2) |
| `JSON_MAX_DEPTH` | 64 levels | the message is refused (§2) |
| `JW_MAX_DEPTH` | 32 levels the writer nests | never: the server writes at most 6 |
| `DIAG_MAX_ERRORS` | 20 errors per check | the rest are dropped, as `mote check` drops them |

Not in Phase 2 (the plan's scope fence: "no editor beyond
diagnostics/hover/definition"): completion, references, rename, symbols,
formatting through the protocol, workspace folders, incremental sync,
progress, configuration.
