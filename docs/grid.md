# Editable virtual grids in Gyr

`gui.datagrid` displays a rectangular view of a model owned by the application. The grid retains two selection endpoints, a scroll position and one active text field. Each frame reads the columns in view and the rows returned by `gui.virtual_begin`, including a small overscan. The layout and text pool limits of `lib/gui` apply to those visible cells.

Run `gyr run examples/datagrid` on macOS to try a million rows and 64 columns. The demo computes the original values on demand and keeps up to 256 edited cells of 128 bytes each. Reverse the row order to see the selection follow the same record.

## Model

Implement these four functions in the module that defines the model type. The compiler checks them against `gui.datagrid.Model` when specializing the grid.

```gyr
pub fn row_id(data: &Sheet, index: u32) -> u32
pub fn row_index(data: &Sheet, id: u32) -> Option<u32>
pub fn cell_text(data: &Sheet, id: u32, col: u32) -> &[u8]
pub fn set_cell(data: &mut Sheet, id: u32, col: u32, value: &[u8]) -> bool
```

Indices and columns are zero-based. Assign each row a unique stable ID. A sorted model can keep an order array and its inverse so both lookups take constant time. Return `None` from `row_index` when filtering removes a row. Removing the active row cancels its edit and clears the selection. Removing only the anchor reduces the range to the active cell.

Supply single-line UTF-8 fields without NUL or tabs. The editor accepts up to `gui.state.TEXT_MAX` bytes. Copy the value passed to `set_cell` into application storage before returning true. Keep display order fixed from `show` through the end of `input`, including a multi-cell paste. Apply sorting or filtering after the input pass.

## Frame

Keep `var grid = datagrid.new()` and a clipboard buffer such as `var scratch: [u8; 16384] = [0; 16384]` across frames. Import `gui.datagrid` and use the split input pass used by the document editor.

```gyr
draw.begin(&mut ui, &mut r, &h, &font)
datagrid.show(&mut ui, &mut grid, &sheet, rows, cols, h.width, h.height, 120.0 * h.scale)
gui.arrange(&mut ui)
gui.interact_begin(&mut ui)
let result = datagrid.input(&mut ui, &mut grid, &mut sheet, &mut scratch)
gui.interact_end(&mut ui)
draw.render(&ui, &mut r)
gfx.end(&mut r)
```

Present the frame as in [the example](../examples/datagrid/src/main.gyr). `input` returns the number of cells written or a `datagrid.Error`. A rejected inline edit keeps the draft open for correction. The width, height and uniform column width are pixels. Row height follows the theme. The horizontal wheel scrolls by column. The vertical wheel and draggable scrollbar use the existing GUI scroll area. For programmatic scrolling, set `grid.left` and call `gui.set_scroll` with `grid.scroll` after the first frame.

| Action | Input |
| --- | --- |
| Select | Click a cell |
| Move | Arrows, Page Up, Page Down, Home, End |
| First or last cell | Command or Ctrl with Home or End |
| Extend a rectangular selection | Hold Shift while clicking or moving |
| Edit | Double-click, Return or F2 |
| Commit an edit | Return |
| Cancel an edit | Escape or move focus away |
| Copy or paste | Command or Ctrl with C or V |

Read `grid.selected`, `grid.cursor` and `grid.anchor` after input. Each endpoint contains its current display row, stable ID and column. `datagrid.contains` checks a display position.

## Clipboard

Copy serializes the selection as tab-separated UTF-8, including offscreen cells. Paste starts at the top-left of the selection and accepts LF and CRLF rows. The grid checks all input fields and bounds before writing. If the model rejects a write at application level, earlier accepted writes remain. A model needing atomic updates should stage changes until `input` succeeds.

Allow four spare bytes in the clipboard buffer for paste. This distinguishes complete input from platforms that stop copying just before a UTF-8 character crosses the end of the buffer. A copy that exceeds the buffer leaves the clipboard unchanged. For tests or a custom clipboard, supply callbacks to `datagrid.input_with` and `gui.interact_begin_with`. The latter handles the text field's own shortcuts while editing.

[The headless tests](../lib/gui/tests/datagrid.gyr) exercise the last cell of a million-by-million logical model in a 400 × 200 viewport. They check that the frame uses fewer than 200 boxes with no drops. These are size and interaction checks, with no frame-rate guarantee.
