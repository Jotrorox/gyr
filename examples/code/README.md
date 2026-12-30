# Gyr Code

Build and open the editor on the current desktop host from the repository root. Skip the
setup command if the build directory already exists.

```sh
meson setup build
meson compile -C build
build/gyr build examples/code -o build/code
GYR="$PWD/build/gyr" build/code examples/code examples/code/src/main.gyr
```

The first argument can be a folder, followed by files to open. With no
arguments Code restores the previous session. Set `GYR` to an absolute path
or put `gyr` on your `PATH`. C-family files use clangd.

## Documents and recovery

Code saves the normal window bounds and maximized state in `window.json`
alongside the session. File associations and dropped files open in tabs.
On quit, choose **Save All**, **Discard** or **Cancel** for changed
documents. The editor stays open if it cannot save every dirty tab.

Unsaved tabs are periodically checkpointed to a per-process recovery
file. After a crash, **Restore** opens the edits in memory and checks
for external changes before saving. Only **Discard** deletes the
previous snapshot at the prompt. Cancelling leaves it available for
the next launch. Code reserves a separate slot for the new session
when possible. A missing dialog provider also preserves recovery data.

Files of 8 MiB or more open automatically in an indexed window.
Use `build/code --large FILE` to force this view for a smaller file.
Opening a large file from a workspace leaves your tabs in place.
Each indexed window checkpoints its edits in the background. After a
crash, reopen the original path to recover the draft and its undo and
redo history, even if the file was deleted. Starting Code without a
filename offers unsaved workspace tabs first, then an indexed draft
when no workspace recovery is pending.

See [desktop setup](../../docs/desktop.md) for platform dependencies and
[large documents](../../docs/large-documents.md) for the indexed editor.

## Set up clangd

Open a C-family file and click **clangd** in the bottom-right status bar.
The setup menu opens once per issue in the current folder. Press Escape
to dismiss it. Click **Set up clangd** to reopen it.

- If clangd is missing or stops, choose **Locate clangd…** to select a
  trusted executable, or install it and click **Retry**.
- Code leaves discovery to clangd when the project root has a `.clangd`,
  `compile_commands.json` or `compile_flags.txt`, or the flags or database
  are in `build/`. Otherwise Code checks `build-debug`, `build-release`,
  `cmake-build-debug`, `cmake-build-release`, `out`, `out/Debug` and
  `out/Release`. It uses a single matching database automatically.
- If several builds match or clangd reports a missing header, select
  the intended `compile_commands.json`. The picker starts in the project
  folder and only allows JSON files. For Meson and CMake projects
  without a database, you can copy a setup command, review and run it
  in the project folder, then click **Retry**.

Code remembers your executable and database choices across restarts for
each project folder. For a file outside the open project, Code uses the
file’s containing folder. Choices live in Code’s user configuration
directory. Opening the same folder through a symlink uses the same choices.

If a saved path disappears, Code falls back to automatic discovery. Click
**Retry** after restoring the file. **Reset** forgets both choices for the
current project only. Code does not install software, run setup commands
or write project configuration.

## Navigate and edit

- **Cmd-P** opens a file by name. Start with `@` for a symbol in this file,
  `#` for a workspace symbol, `:` for a line or `>` for a command.
  **Cmd-Shift-P** opens the command palette directly.
- **Cmd-Alt-O** opens a folder. **Cmd-Shift-O** now lists document symbols.
  **Ctrl-minus** goes back and **Ctrl-Shift-minus** goes forward.
- The file tree and Quick Open update automatically when files or folders
  are created, renamed, moved or deleted, including by other programs.
  Folders you expanded stay open as long as their paths stay the same.
- Click a file in the tree to preview it in an italic tab. Double-click,
  edit or drag its tab to keep it. The insertion line shows where it will land.
- In the Gyr breadcrumb, click a folder to start Quick Open with its path,
  the filename to list document symbols when connected, or a declaration to
  jump to its source. **Ctrl-minus** returns to the previous position.
- At a line end, the selected completion previews the remaining text when
  it matches what you typed. Tab or Return accepts it. Escape dismisses it.
- **Cmd-\\** splits the editor. Click a pane or use **Cmd-Alt-Right** to focus
  it, then choose its file in the tab bar.
- **Alt-Shift-Right** expands the selection and **Alt-Shift-Left** shrinks it.
  The editor uses words, delimiters, lines and blocks. Select an identifier
  to highlight other occurrences. Return indents inside braces. Tab and
  Shift-Tab indent and outdent selected lines.
- **Cmd-.** requests a quick fix. **Cmd-Shift-Space** shows signature help.
  The palette toggles semantic highlighting, inlay hints and sticky headers.
  Hints appear at line ends. The Gyr breadcrumb and sticky header use a
  local scan for top-level declarations. Code runs one language server at a
  time and syncs its open files, including edits in inactive tabs.
- **Cmd-Alt-G** or a gutter change marker previews a Git change against HEAD.
  Revert edits the buffer. Undo restores the hunk before or after a save.

## Build, run and inspect Gyr

Use **Cmd-Shift-B** to build, **F5** to run and **Cmd-Shift-U** or the
gutter marker to run a test. Use the Gyr menu to run a suite, inspect
the AST, IR, assembly or memory usage, and see registers and pin claims
for supported devices. Selecting a target affects compiler commands and the
language server for this session. It leaves the project manifest unchanged.

Commands read saved files. Code prompts to save an edited active file and
warns about unsaved Gyr tabs. The output panel retains up to 32 MiB per run.
Use the integrated terminal for programs that need interactive input.

## Search, save and recover

**Cmd-Shift-F** searches files. Escape stops the search. Code reads open
buffers directly and scans closed text files up to 8 MiB in a worker. It
keeps the first 100,000 previews and counts further matches.

**Cmd-Shift-H** replaces across files. Code confirms the count and skips
files that changed during confirmation. **F2** renames a symbol after the
language server supplies its edits. Each operation makes one undo step per
open file. Code warns when a change may exceed the 256 KiB undo buffer.
Closed files are written directly and have no editor undo. Each file saves
atomically. If a later write fails, earlier changes remain in place.

Saving through a symbolic link updates its target. Replacing an existing
file preserves ordinary read, write and execute permissions. Other hard
links still refer to the old file. Ownership, ACLs and extended attributes
may change.

Code periodically snapshots unsaved tabs, including untitled buffers, in
the configuration directory. After an unexpected exit, choose Restore to
load the snapshot into memory. The original files stay untouched until
you save. A clean exit clears the snapshot.

## Customize shortcuts

Open **Preferences: Keyboard Shortcuts** in the palette. Edit
`keybindings.json`, save and restart Code. Use exact palette titles and
one printable ASCII key with Cmd, Ctrl or Alt and optional Shift. An empty
string disables the shortcut.

```json
{
  "Gyr: Run": "Cmd-Shift-R",
  "Go: Document Symbols": ""
}
```

The configuration directory defaults to `$XDG_CONFIG_HOME/gyr-code` or
`$HOME/.config/gyr-code`. Set `GYR_CODE_CONFIG` to override it.

## Tests

Run `build/code --headless` for editor interactions or
`sh test/gui/run.sh "$PWD/build/gyr" "$PWD"` for the integrated suite,
including temporary language-server and compiler fixtures on macOS.
