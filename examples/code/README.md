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

On macOS, run `build/gyr build --release --bundle examples/code -o "build/Gyr Code.app"`
to create a new Finder app with file associations.

## Verilog and SystemVerilog

Code recognizes Verilog sources and headers (`.v`, `.vh`) and SystemVerilog
sources and headers (`.sv`, `.svh`). For an untitled tab or another extension,
click the language in the status bar or search for **Verilog** in the
command palette. The mode applies to that tab.

Both modes highlight keywords, types, directives, macros, system tasks and
numeric literals. **Cmd-/** toggles line comments. Type a single apostrophe
for literals such as `8'hFF` and `'0`. Brackets and double quotes still follow
the auto-close preference.

## FPGA projects on Apple Silicon

Use `tools/code-fpga.sh` from the repository root to build the FPGA edition.
The script uses the built Gyr compiler and Xcode's Swift compiler, verifies
a pinned Verible download, then signs and archives the app in `build/FPGA`.
Pass a different output directory to keep multiple builds. For the
paths used below, run `tools/code-fpga.sh build/FPGA-Studio` in a fresh
output directory. The editor and worker target macOS 11 or later. This Verible executable targets
macOS 26.5 or later.

The FPGA edition bundles `gyr-fpga` and `verible-verilog-format`. Install
OSS CAD Suite separately. The MinePGA tools also use Python 3 and the
project's own generators and packet decoder. The worker looks in `GYR_FPGA_BIN`,
`~/.bin/oss-cad-suite/bin`, the standard Homebrew and system directories
and the inherited PATH. Surfer is optional. The ordinary editor build can
find the same two helpers beside the editor or on PATH.

Open a project folder and select **FPGA** in the sidebar. The editor
discovers HDL files, recognizes testbench names such as `tb.sv` and
`*_tb.sv`, and groups the design, tests, constraints and outputs. Click
a module instance to open its source. Hover for elaborated parameters and
connections. Refresh the tree after editing the project.

In HDL files, **F12** follows a definition and **Shift-F12** lists its
references. In `.clk(clk)`, select the first name for the child port or
the second for the connected signal. Slang resolves elaborated signals,
including hierarchical uses. References show implicit connections at
`.*` and skip comments and quoted strings. Type `dut.` for the members
of that instance. Navigation works best with the intended top and
testbench selected. Unelaborated modules, macros and escaped identifiers
can have incomplete results.

**FPGA → Project Settings** opens or creates `fpga.json`. Set the source
order, top module and testbench explicitly for a multi-module design.
Use project-relative paths. For example, a small design might use this file.

```json
{
  "board": "iCEBreaker",
  "top": "top",
  "sources": ["rtl/counter.sv", "rtl/top.sv"],
  "testbench": "top_tb",
  "tests": ["sim/top_tb.sv"],
  "includes": ["rtl"],
  "defines": [],
  "constraints": "top.pcf",
  "frequencyMHz": 12,
  "simulator": "iverilog",
  "formal": "top.sby"
}
```

Slang analyzes open buffers after a pause in typing. Verilator adds
lint checks on open and save. Use **Problems** for diagnostics,
**Ctrl-Space** for completion, **Cmd-I** for the selected signal's type,
**F12** for a definition and **Shift-F12** for project-wide references.
**Format on Save** uses Verible. Place the caret
in an elaborated module and choose **Generate Module Instance** or
**Generate Testbench** for a new, unsaved SystemVerilog tab.

The `simulationDefines`, `synthesisDefines` and `lintDefines` arrays
extend `defines` and replace macros with the same name. The corresponding
`simulationIncludes`, `synthesisIncludes` and `lintIncludes` arrays add
include directories. Set `lintEnabled` to false to disable Verilator lint.
MinePGA treats initialization alongside an `always_ff` writer as a warning
and reserves `RXD` in the CST. Use `strictDrivers` and `reservedPorts` to
override those defaults. Conflicting procedural writers remain errors.

### Build, debug and program

With an HDL, constraints or `fpga.json` tab active, the following shortcuts
run the project from disk. The **FPGA** menu and the panel's tool selector
also work from other tabs. Run simulations, builds and proofs only in
projects you trust. They run local tools and project code.

| Shortcut | Action |
| --- | --- |
| F5 | Simulate with Icarus or set `simulator` to `verilator` |
| F6 | Open the integrated VCD or FST waveform viewer |
| F7 | Synthesize with Yosys |
| Cmd-Shift-B | Synthesize, route with nextpnr and pack a bitstream |
| F9 | Confirm the board and project, rebuild, then run openFPGALoader |
| Shift-F9 | Toggle an RTL breakpoint on the current line |
| F10 | Run the configured SymbiYosys proof and inspect a counterexample |

Use **Pins** to select iCEBreaker (UP5K, SG48), ULX3S-25F, ULX3S-45F,
ULX3S-85F (ECP5, CABGA381) or Tang Primer 25K (GW5A-25A).
Select a port, choose a package pin or enter its name and click **Assign**
to update the PCF, LPF or CST file. The
grid shows package pins from the installed device database. Confirm
board wiring and electrical standards against the board documentation.
The editor also highlights XDC, SDC and CST files. Pin validation checks
recognized assignments for duplicate pins and ports, unknown top-level
ports and invalid package pins where a database is available.

The **Log** streams tool output. Click a source location to open it.
**Timing** shows utilization and clock changes since the last successful
build for the same top and board. Select critical paths for source links
or **Floorplan** to explore logic density, memory, DSP and I/O placement.
**Sweep seeds** tries seeds 1, 2 and 3 and keeps the passing route with
the best worst-case clock margin. Set `routingSeeds` to one to eight
distinct positive seeds, or `routingSeed` to pin subsequent builds to a
specific seed. Outputs are under `.gyr/fpga/`. The board profile selects
`top.bin`, `top.bit` or `top.fs`. To use the serial monitor, select **UART**, choose
the device and baud rate, then **Connect**. It uses 8N1 in the integrated
terminal. **Restart** disconnects and returns to a shell.

### Tests and MinePGA

Open the MinePGA folder and choose **FPGA**. The editor recognizes the
RTL and `constraints/primer25k.cst` without creating a project file.
It targets 50 MHz, adds `src` to the include path, and uses Yosys,
nextpnr-himbaechel and gowin_pack with `--mspi_as_gpio`. Open **Project**
to save the detected settings in `fpga.json` before customizing them.
Run these actions only on trusted projects. Simulations, world previews,
packet decoding and ROM generation can execute code from the project.

1. In **Tests**, expand the panel for more space. Double-click **Login,
   world and keep-alive** under `tb_mc_server`, or select it and press
   **Run Selected**. The simulator runs the prerequisite steps and stops at the
   end of the selected scenario. A passing scenario leaves the whole
   bench marked **PARTIAL**. Choose the parent to run the full bench.
   **Run All** runs every bench and **Rerun Failed** uses the saved results.
   **F5** selects the active bench or the one matching the current RTL.
2. Select **Packets → Decode**. Filter the captured stream, inspect fields
   or hex bytes, and click a timed row to open its waveform position.
   Set `packetExpected` to a project-relative reference hex file to locate
   differences. Older `build/join_tx.hex` captures can lack timestamps.
   The inspector accepts up to 4 MiB and 4,096 frames.
3. In **States**, choose `mc_play.st`. Follow transitions, inspect incoming
   and outgoing edges, jump to RTL, or use **Long hold** to find stalls.
   The scanner recognizes common enum, case and one-hot patterns. Recorded
   transitions supplement the static graph. Durations use clock cycles
   when a clock period can be inferred and trace ticks otherwise.
4. In **World**, enter a seed and X/Z coordinates and select **Map**.
   Explore surface blocks, biomes and heights over nine chunks.
   **Compare RTL** runs the world generator in Icarus and compares bytes
   and packet boundaries with `tools/gen_world.py`. Select a difference
   to see its waveform. Run the server through **Logout and movement**,
   then choose **Events** to inspect saved rejoin coordinates, yaw and
   pitch. Later scenarios add water and falling blocks. Select an arrow
   to recenter the map on a distant event.
5. In **UART**, connect at 115200 baud. Inspect link, network and save
   status, pause on a recent sample, or use **Raw Terminal**. **Record**
   saves received bytes. When disconnected, **Open log** replays a status
   recording at the nominal two samples per second.

**Assets** shows missing and stale ROMs, headers and reference files.
The runner generates required reference data in `.gyr/fpga/refs` as
needed. **Regenerate ROMs…** asks before replacing generated files under
`src`. It requires your own Minecraft 26.3 client JAR. Set `minecraftJar`
if the client is outside the standard macOS launcher directory.

On the Tang Primer, **F9** or **Program SRAM…** loads the design until
power-off. **Timing → Write flash…** separately confirms a persistent
write. Back up the world saves at `0x7F0000–0x7FFFFF` first. The editor
checks the image size, but the programmer's erase behavior still matters.

Simulations run in fresh directories by default. MinePGA uses a private
copy with its original directory layout. For other projects,
set `stagedFiles` to an array of project-relative fixture paths, or
`workingDirectory` to run in place. Use `plusargs` for simulator arguments
beginning with `+` and `simulationTimeout` for a limit of 1–7200 seconds.
The default is 180 seconds, or 1200 for MinePGA. Per-bench overrides go
under `testOptions`, keyed by testbench module name.

### Faster tests and live scenarios

In **Tests**, choose **Affected** to run benches that depend on the
current file. A successful full run with matching inputs can be skipped.
**On save** asks before enabling this for the current project and editor
session. It queues up to eight distinct RTL files and waits for a pause
in editing and an idle worker. Include generated files and fixtures in
the project settings. For dependencies assembled dynamically in HDL or
scripts, use **Run All**.

Independent benches can run in parallel. In-place runs are serialized.
The compiler cache lives in the user's cache directory. It checks input
contents, compile options and tool identity before reusing a simulator.
Explicitly running a test always executes it again.

- **Fast** requests Verilator for this session. Install Verilator and
  the Xcode command line tools. The seven recognized MinePGA benches
  support this mode. A private copy of the server health check uses a
  binary32 conversion helper. A modified check falls back to Icarus.
  Use Icarus for four-state behavior and to investigate X and Z values.
- **Live** starts Icarus and pauses before a selected MinePGA server or
  worldgen scenario. Review the tick and up to four signal values. Click
  the pause entry in **Log** to see the source. **Next scenario** advances
  the same simulation to the next boundary. **Continue** finishes the
  bench. **Stop** releases live state. Paused time counts toward the timeout.
- **Replay** opens the most recent matching VCD at the selected scenario.
  It checks the input and recording contents and requires that the run
  reached that scenario. It does not restart a saved simulator process.

Merge any of these optional settings into `fpga.json`. The **Fast** and
**Counters** switches enable options for this session without rewriting
the file. Turning them off restores the project defaults. Per-bench
settings in `testOptions` take precedence.

```json
{
  "simulationCache": true,
  "simulationJobs": 4,
  "fastSimulation": true,
  "simulationSeed": 1,
  "coverageEnabled": true,
  "testOptions": {
    "tb_mc_worldgen": { "simulator": "iverilog", "debugSignals": ["spot_ok", "live_ok"] }
  }
}
```

Choose 1–8 jobs. The default is the processor count capped at four.
Verilator seeds range from 1 to 2147483647.

### RTL breakpoints and coverage

1. Select a test. Click the left edge of an HDL line or press **Shift-F9**.
   Add a watch by name in **Debug** or select a signal in **Waves** and use
   **+ Watch**. The editor keeps up to 16 breakpoints and 16 watches.
2. Use **Record** to run an instrumented Icarus copy. Supported procedural
   assignments, task calls and block entries get execution markers.
   **Index** links an existing trace to the saved RTL. Without an execution
   marker, writer and state matches are inferred from signal changes.
3. Use **Previous** or **Continue** to seek an event. A condition such as
   `fq_full && !fq_we` filters hits. With no breakpoint, it finds when the
   condition becomes true. Comparisons use settled unsigned values up to
   64 bits, with `!`, `&&` and `||`. Multiple executions in one tick can merge.
4. Step by clock, signal change or writer. **State RTL** reveals the current
   state. Watches show inline values. **Waves**, **States** and timed packet
   rows use the same cursor. The cycle controls can extrapolate a short
   reference clock. Use **Live** for a running simulation at a scenario boundary.

For a short MinePGA example, select **Server list and ping** in **Tests**.
Open `src/mc_play.sv`, find `st[S_BH_CHK]: begin`, set a breakpoint, then
add `fq_full` and `fq_we` as watches. Leave the condition blank. Choose
**Record** and then **Continue** to visit each header check. The queue
signals can stay low across several hits. Zoom in on the corresponding
time in **Waves**.

Open **Coverage** after simulation. A waveform supplies observed states,
transitions and toggles. Enable **Counters** before a test for branch and
condition counts. Icarus instruments supported procedural `if` decisions
and logical terms. Verilator uses its native counters. The report separates
unknowns from misses, groups results by module, suggests tests and compares
recent reports with revision labels in `.gyr/fpga/coverage.json`. A missing
transition can be unreachable. Review the source before treating it as a
test gap. **Gutter** toggles the line markers. Rerun after changing RTL.

### Schematics and implementation performance

- In **Schematic → RTL**, expand modules, filter clocks, resets, RAM or
  muxes, and follow a signal's drivers and loads. **Logic cone** traces up
  to 12 hops and stops at storage elements. Source dependencies are static
  approximations. After synthesis use **Cells** for technology pins and
  nets. A routed build adds **Critical** path highlights.
- Build a bitstream and open **Profile**. Inspect resources by module,
  RAM packing, register and LUT fan-out, combinational depth, clock
  history, and candidate pipeline boundaries. Select a row to jump to RTL.
  **Heatmap** toggles timing annotations. Hierarchy names and source
  locations depend on the toolchain. Packing estimates use matched physical
  sites and declared memory dimensions. Verify latency changes in simulation
  and run timing again.
- Set `profileBudgets` to an object in `fpga.json` for build warnings.
  Supported limits are `LUT`, `FF`, `ALU`, `BRAM`, `DSP`, `maxFanout`,
  `maxDepth`, `minMHz`, `maxDropMHz` and `minPackingPercent`. For example,
  `"profileBudgets": {"BRAM": 52, "minMHz": 50}` reserves four of the
  Tang Primer 25K's 56 blocks for debug and flags a missed clock target.

### Tang Primer 25K logic analyzer

**Analyzer → Scan** lists available signals. Choose a MinePGA preset such
as **Save** or **FIFO**, or select up to 32 bits of probes, including bus
slices. Choose 16–2048 samples in powers of two, the number of pre-trigger
samples and a trigger signal. Modes include rising or falling edges, high,
low, equality and change. The worker checks estimated capture memory
against the latest build and `analyzer.maxBRAM` (default four blocks).
For other designs configure `clock`, `tx` and optionally `reset` inside
the `analyzer` object.

**RTL only** generates and checks the isolated design. **Build .fs** routes
a separate `.gyr/fpga/analyzer/<id>/analyzer.fs`. It never programs the
board. This image uses TXD for binary capture instead of status telemetry.
Load the diagnostic image separately into SRAM and close other serial
readers. The normal Program action rebuilds the ordinary image.

Use **Read UART** at 115200 baud or **Import** a saved binary frame. Open
**Waves** for the decoded capture. **Compare** aligns a simulation VCD
at the trigger or a specified tick and displays mismatches and unknown
values. Restore the normal image to resume status telemetry.

### Debugging a waveform

Open or drop a `.vcd` or `.fst` file to inspect a recording in **FPGA →
Waves**. You can keep editing the current tab. VCD files open directly
without a project or a simulator. FST files use `fst2vcd` from OSS CAD
Suite. **Reload** reads the current recording again.

For a new simulation, include `$dumpfile("wave.vcd")` and `$dumpvars`
in the testbench. The simulator runs in a fresh directory and publishes
the first VCD as `.gyr/fpga/wave.vcd`. The optional `wave` setting points
**F6** to a project-relative VCD or FST.

- Right-click a signal and choose **Show in Waveform**. Filter by part of
  a hierarchical name, or use `=clk` for all signals named exactly `clk`.
  **Pin** keeps tracks at the top across simulation runs in this session.
- Drag on a trace to scrub through time. **Prev** and **Next** step through
  the selected signal's settled changes. **X/Z** finds its next unknown
  or high-impedance value. Click an assertion timestamp in the log to
  jump to the failure.
- Use **+** and **−** to zoom around the cursor. Drag the overview strip
  under the time ruler to pan. **Fit** restores the whole trace.
- Choose **Mark A** or Shift-click the plot. Move the cursor to measure
  the shaded interval. The ruler displays Δ in units of the VCD timescale.
- Switch between **Binary**, **Hex**, **Unsigned** and **Signed**. Signed
  buses use two's complement. Decimal modes preserve X/Z bits as binary.
  The selected value also appears beside matching source lines.

The preview reads up to 16 MiB, 512 signals and 512 bits per signal with
a bounded sample buffer. Choose **Surfer** for the full recording. Save
a Surfer layout as `.gyr/fpga/layout.surf.ron` to reuse it.

Run the optional hardware-free integration checks with the packaged app.

```sh
worker="$PWD/build/FPGA-Studio/Gyr Code.app/Contents/MacOS/gyr-fpga"
export GYR="$PWD/build/gyr"
for suite in fpga fpga_diagnostics fpga_states fpga_gowin fpga_debug fpga_profile fpga_schematic fpga_analyzer; do
    sh "test/gui/$suite.sh" "$worker" || exit 1
done

# These tests use private copies of a trusted MinePGA checkout.
# Set MINEPGA_FULL=1 to run every bench and check the late gameplay events.
# Set MINEPGA_ROUTE=1 to exercise Profile and the mapped schematic in the editor.
export MINEPGA="$HOME/Projects/minepga"
for suite in fpga_mine fpga_packets fpga_world fpga-tests fpga_accel fpga_checkpoint fpga_coverage fpga_fast; do
    sh "test/gui/$suite.sh" "$worker" "$MINEPGA" || exit 1
done
```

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
