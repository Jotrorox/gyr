# Large documents and bidirectional editing

Use the [ordinary document editor](stdlib.md#a-document-editor) for a growing
UTF-8 array with folding, soft wrapping and multiple selections. For frequent
edits far from the end of a large file, `gui.editor.PieceTable` provides
indexed line lookup, range reads and a single-selection editor. Both widgets
use the same monospace row layout and visual caret geometry.

## Open a large file in Gyr Code

Gyr Code automatically uses the [indexed view](../examples/code/src/large.gyr)
for files of 8 MiB or more. Files with a pending indexed draft also use
this view, even after truncation or deletion. To use it explicitly for a
smaller file, run this command from the repository root.

```sh
build/gyr run examples/code -- --large path/to/large-file.gyr
```

In an existing build, run `code --large FILE`. Use **Cmd-L** on macOS
or **Ctrl-L** on Windows and Linux, enter a one-based line number and
press Return. **Cmd-S** or **Ctrl-S** saves the file. Add Shift for
**Save As**, which requires a new filename. Closing with unsaved edits
offers Save, Discard and Cancel. A failed save keeps the window open.

The view uses a single selection, a line-number gutter, undo and redo,
and syntax colours computed independently for each visible line. A block
comment that starts above the viewport can lack its comment colour.
Each indexed document has its own window. Workspace tools, language servers,
folding and soft wrapping are unavailable in this view.

Opening requires valid UTF-8 without NUL bytes. The import buffer and
piece table must both fit in memory while loading. An input or saved
file must be smaller than 4,294,967,295 bytes. Available data stacks
and the number of line breaks can impose a lower limit. Uniform CRLF
files use LF in the editor and CRLF on disk. Mixed endings are kept as
loaded and new line breaks use LF. The status bar counts editor bytes.

Saving streams the pieces to a temporary file beside the original,
preserves the original's read, write and execute permissions, syncs the
file and renames it into place. A symlink is resolved when the file opens.
Before replacing the original, Code compares the on-disk contents to the
digest recorded at open or the last save. If another program changed or
removed the file, use **Save As** to keep both versions. This check is
optimistic. A concurrent writer can still race the final check and rename.
Opening and saving scan the entire file synchronously.

### Recover edits and restore the session

The [indexed recovery code](../examples/code/src/large_recovery.gyr)
uses Code's configuration directory, including `GYR_CODE_CONFIG` when
set. A dirty document schedules a checkpoint after 750 ms. Subsequent
typing does not postpone that deadline. The editor sends 16 KiB blocks
to a [background writer](../examples/code/src/large_writer.gyr). It yields
to input when the queue fills, after 1 MiB or after roughly 1 ms. The
writer checksums the data, writes and syncs a private temporary file,
then atomically replaces the previous `indexed-*.gci` checkpoint.
A separate lock protects each live window.

The checkpoint carries the source path, original size, modification time
and digest, newline convention, selection and scroll offsets. It also
stores the original text, the edits on the current undo branch and the
position between undo and redo. **Restore** validates and replays the
history before replacing the document. Older text-only drafts still
open with an empty history.

Changes made during a write schedule a follow-up checkpoint. Editing
after Undo can replace part of the history being exported. In that case
Code cancels the incomplete export and checkpoints the new branch.
Save, Save As and Discard prevent pending writes from restoring a stale
draft after cleanup. A failed save keeps the edits.

After an interruption, start Code with no arguments to recover the newest
available indexed draft, or open its original path directly. If there are
unsaved workspace tabs, Code offers those first on a launch without
arguments. The snapshot can restore a deleted source file into memory.
**Restore** keeps the original on-disk fingerprint, so an external edit
or a deletion still blocks Save. Choose **Save As** to keep the draft
under a new name.
**Discard** removes the offered snapshot. Cancel, an unavailable prompt,
or a failed restore leaves the previous snapshot untouched. Code uses a
separate checkpoint for subsequent edits.

A clean primary indexed window records the last path and view in
`indexed-session.bin`. On the next launch without arguments Code can
return to that document. It restores the selection and scroll only when
the file still matches. Secondary windows checkpoint their edits
independently and leave the primary session choice intact.

The draft includes deleted text that Undo can restore. Disk space must
cover the old and new snapshots during replacement. The encoded history
must fit in fewer than 4,294,967,295 bytes and recovery needs room to
rebuild the piece table. Edits since the last successful checkpoint can
be lost. A clean session restores the view only.

Run `build/gyr run examples/code -- --headless` to exercise the
[indexed view tests](../examples/code/src/large_headless.gyr), including
a jump through 100,000 lines, an edit delivered with a close request,
CRLF saves, overlapping edits and writes, recovery of undo and redo,
older drafts and conflicts with external writes. The
[X11 regression test](../test/desktop/x11.sh) interrupts an indexed
editor process, checks the file after Undo and Redo and verifies the
next clean launch.

## Using the indexed editor

Create a table and an editor state once per document. The application can
release its input buffer after loading. Handle a failed load before switching
the active document. Reset the view when loading a different file.

```gyr
use gui
use gui.editor as edit
use gui.draw

var doc = edit.piece_table()
var view = gui.editor_state()
assert(edit.piece_load(&mut doc, "first line\nאבג\nlast line\n"))
```

Inside a frame, declare the widget before arrangement. Process input while
the frame's events are still available and draw the text before overlays.

```gyr
let id = edit.piece_editor(&mut ui, &gui.editor_opts())
gui.arrange(&mut ui)
gui.interact_begin(&mut ui)
edit.piece_input(&mut ui, id, &mut doc, &mut view)
gui.interact_end(&mut ui)
draw.render_main(&ui, &mut renderer)
draw.piece_editor(&ui, &mut renderer, id, &doc, &view)
draw.render_overlays(&ui, &mut renderer)
```

`gui.changed(&ui, id)` reports edits. Use `piece_input_with` for a custom
clipboard. The [benchmark](../lib/gui/bench/src/main.gyr) uses that path
to edit a different line in a million-line source each frame.
`draw.piece_editor_with` accepts the same line-numbered painter, palette,
search query and annotation callback as `draw.editor_annotated_lines`.
The painter receives the full logical line and up to `draw.PAINT_MAX`
kind bytes. An annotation can add a suffix of up to 512 bytes on a line
that fits the paint buffer.

The view stores absolute UTF-8 byte offsets. To jump to a line, set
`view.caret` and `view.anchor` to `edit.piece_line_start(&doc, line)`,
clear `view.trailing` and `view.anchor_trailing`, then call
`edit.piece_reveal(&geometry, &doc, &mut view)`. Obtain the geometry after
arrangement with `edit.geo(&ui, edit.node_of(&ui, id), edit.piece_lines(&doc) as u32)`.
Use `piece_point` for a popup or an IME candidate window.

The indexed widget supports mouse selection, the wheel, keyboard navigation,
typing, indentation, deletion, clipboard actions, undo and redo. It uses
one selection and one row per logical line. It ignores `wrap` and `folding`.
The renderer reads only the visible rows with a small margin. Local keyboard
commands read neighbouring lines, a page move reads a page on each side,
and operations on an entire block can read the block. Clipboard export
needs contiguous bytes. A single very long line still costs time and
scratch space proportional to its length. Large vertical pixel coordinates
use the GUI's existing single-precision scroll positions.

## Storage and indexing

The [piece table](../lib/gui/src/editor/pieces.gyr) keeps the original
bytes and all insertions in one append-only source. An AVL tree orders
slices of that source. Each subtree counts bytes and line feeds. Each
piece indexes a range of the source's sorted line-feed offsets. Splitting
a piece uses binary search, so inserting near the start of the original
file leaves the suffix and its line index in place. Adjacent typing
extends the preceding piece when the source ranges are contiguous.

| Operation | Behaviour |
|---|---|
| `piece_len`, `piece_lines` | Read the root totals in constant time. An empty document has one line. A final LF starts an empty line. |
| `piece_line_start` | Find a zero-based line in logarithmic tree time. A line past the last one returns EOF. |
| `piece_line_of` | Descend by byte count, then binary search the piece's line feeds. The LF belongs to the preceding line. |
| `piece_replace` | Replace a half-open byte range. Work scales with inserted bytes and pieces touched, with logarithmic tree updates. Invalid ranges, empty edits and insufficient reservation return false. |
| `piece_read` | Append a byte range to a growing array. |
| `piece_visit` | Stream the range in document order. For saving, visit `0..piece_len` and return false from the callback on a failed write. |
| `piece_undo`, `piece_redo` | Restore source slices and return the new caret position, or `None` if unavailable. Each splice is one step. |

The storage API is byte-oriented. Callers making direct edits must choose
valid UTF-8 boundaries and move their view's selection as appropriate.
The line index counts LF. Normalize line endings on import if needed.
Deleted nodes are reused. The source retains previous insertions, including
abandoned redo branches, until the next `piece_load`. Saving and reopening
compacts it and discards history. The source, index, tree, history and
layout scratch arrays use Gyr's [data stacks](concept.md), each with its
own reservation. The indexed editor still requires the source to fit in
memory.

## Visual order

Each logical line is a bidirectional paragraph. The resolver handles
embeddings, isolates and paired brackets before the editor applies
whitespace reset and visual reordering to each wrapped row. A frame
reuses paragraph levels across continuation rows. Directional controls
do not occupy cells. The renderer shapes directional runs with the
configured monospace face and fallback and places the resulting glyphs
in the editor's fixed cells.

Left and Right cross visual grapheme boundaries. Up, Down and page moves
retain a visual column. At a direction change, the end of the preceding
grapheme and the beginning of the next one can put a single byte offset
at two positions. `trailing` chooses the preceding grapheme's end.
`anchor_trailing` records the other endpoint's affinity. Clicking on either
side chooses the corresponding position. A selection remains a logical
byte range for copying and replacement. The renderer splits that range
into the visual intervals it covers, including for search and bracket
highlights. The [layout tests](../lib/gui/tests/editor_bidi.gyr) cover
these cases and the [indexed widget tests](../lib/gui/tests/editor_pieces.gyr)
compare editing and history with a flat buffer.

## Benchmarks

Run all cases with `build/gyr run lib/gui/bench -- 300`, or append a case
name to isolate it. The benchmark warms up for 30 frames, then reports
the trimmed mean over the middle 80 percent of measured frames and the
90th percentile. CPU time covers declaration through renderer flush.
GPU submission and waiting are measured separately. Each document case
asserts that the GUI and renderer dropped no work. Before timing `bidi`,
an [offscreen readback](../lib/gui/bench/src/bidi_check.gyr) checks glyph
colours after reordering, split selection fills and both caret positions
at a direction change.

One 300-frame offscreen Metal run on an Apple M5 at 2080 × 1360 pixels
gave these results. The test faces are deterministic. System load affects
the timings. The benchmark has no timing threshold.

| Case | Workload | CPU mean (ms) | CPU p90 (ms) | Submit and wait mean (ms) |
|---|---|---:|---:|---:|
| `document` | Scroll 100,000 short source lines | 0.42 | 0.48 | 1.47 |
| `long-lines` | Scroll both axes through 256 lines of 16 KiB each | 3.23 | 3.75 | 3.47 |
| `syntax` | Lex and colour visible lines in a 100,000-line file | 0.79 | 0.94 | 2.48 |
| `annotations` | Add search matches, marked identifiers and formatted suffixes to the syntax case | 1.07 | 1.24 | 2.58 |
| `selections` | Scroll with 1,025 selections and focused carets | 1.46 | 1.84 | 4.73 |
| `pieces` | Jump, type and repaint across one million source lines | 0.49 | 0.56 | 1.88 |
| `bidi` | Scroll painted Hebrew, Arabic and Latin text with a mixed-direction search | 1.83 | 2.49 | 3.65 |
