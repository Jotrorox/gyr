import Foundation

nonisolated(unsafe) var cancelled = false
signal(SIGTERM) { _ in cancelled = true }
signal(SIGPIPE, SIG_IGN)
let args = CommandLine.arguments
func arg(_ i: Int) -> String { i < args.count ? args[i] : "" }

func main() throws {
  let action = arg(1)
  if action == "lsp" {
    try serve()
    return
  }
  if action == "uart" {
    do { try serial(arg(2), arg(3)) } catch {
      print(error.localizedDescription)
      exit(1)
    }
    return
  }
  if action == "devices" {
    for device in try fm.contentsOfDirectory(atPath: "/dev").sorted() where device.hasPrefix("cu.")
    {
      record("U", "/dev/" + device)
    }
    return
  }
  guard args.count >= 4 else {
    throw Failure("Usage: gyr-fpga action project-directory source [argument] [value]")
  }
  let folder = URL(fileURLWithPath: arg(2), isDirectory: true)
  let file = URL(fileURLWithPath: arg(3).isEmpty ? "fpga.json" : arg(3), relativeTo: folder)
    .standardizedFileURL
  let traceOnly = action == "wave" || action == "surfer"
  var project = try Project(root: folder, source: file, traceOnly: traceOnly)
  if !traceOnly && action != "run-worker" { record("D", project.top, "", project.root.path) }
  switch action {
  case "settings", "board":
    try project.configure(action == "board" ? arg(4) : "")
    if action == "settings" || project.files.isEmpty { return }
  case "surfer":
    try project.openSurfer(signal: arg(4), cursor: arg(5))
    return
  case "wave":
    let url = try project.trace()
    if url.pathExtension.lowercased() == "fst" {
      let preview = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString + ".vcd")
      defer { try? fm.removeItem(at: preview) }
      _ = try run("fst2vcd", ["-f", url.path, "-o", preview.path], cwd: project.root)
      try waveform(preview, original: url)
    } else {
      try waveform(url)
    }
    return
  case "formal":
    let file = try project.local(project.settings["formal"] as? String ?? project.top + ".sby")
    guard exists(file) else { throw Failure("Set formal to a .sby project in fpga.json") }
    try project.prepare()
    let job = project.output.appendingPathComponent("proof-" + UUID().uuidString)
    // SymbiYosys uses unquoted work directory names in its generated scripts.
    let scratch = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
    defer { try? fm.removeItem(at: scratch) }
    let rc = try run(
      "sby", ["-d", scratch.path, file.path], cwd: file.deletingLastPathComponent(), seconds: 900,
      allowFailure: true)
    if exists(scratch) { try fm.moveItem(at: scratch, to: job) }
    if let walk = fm.enumerator(at: job, includingPropertiesForKeys: nil) {
      for case let trace as URL in walk where trace.pathExtension == "vcd" {
        record("F", trace.lastPathComponent, "Counterexample", trace.path)
        try waveform(trace)
        break
      }
    }
    if rc != 0 { throw Failure("Formal check failed. Inspect the proof log.") }
    return
  case "checkpoint":
    try project.checkpoint(selection: arg(4))
    return
  case "debug":
    try project.debug(trace: arg(4))
    return
  case "debug-run":
    try project.debugRun(selection: arg(4), breaks: arg(5))
    return
  case "coverage":
    try project.coverage(trace: arg(4))
    return
  case "schematic":
    try project.schematic(selection: arg(4))
    return
  case "profile":
    try project.profile()
    return
  case "analyzer", "capture-build", "capture-read", "capture-compare":
    try project.analyzer(action, arguments: Array(args.dropFirst(4)))
    return
  case "run-worker", "run-affected", "replay-test", "simulate", "tests", "run-test", "run-all",
    "run-failed", "assets", "regen-rom":
    let environment = ProcessInfo.processInfo.environment
    if environment["GYR_FPGA_FAST"] == "1" { project.settings["fastSimulation"] = true }
    if environment["GYR_FPGA_COVERAGE"] == "1" { project.settings["coverageEnabled"] = true }
    try project.testAction(action, selection: arg(4))
    return
  case "states":
    try project.states()
    return
  case "packets":
    try project.inspectPackets()
    return
  case "world", "compare-world", "world-events":
    try project.world(action, seed: arg(4), x: arg(5), z: arg(6))
    return
  case "program", "flash":
    guard let board = project.board, board.name == arg(4), project.root.path == arg(5) else {
      throw Failure("Refresh and confirm the selected board first.")
    }
    guard action != "flash" || board.gowin else {
      throw Failure("Persistent programming requires the Tang Primer 25K profile")
    }
    try project.checkAssets()
    // Rebuild with the confirmed board and project before programming.
    let design = try project.analyze()
    guard !design.issues.contains(where: { $0.severity == 1 }) else {
      project.show(design)
      throw Failure("Fix errors before programming")
    }
    try project.synthesize(route: true, design: design)
    try project.program(flash: action == "flash")
    return
  default: break
  }
  if action == "check", !project.tests.isEmpty && !project.tb.isEmpty {
    let sim = try project.analyze(simulation: true, lint: true)
    for i in sim.issues where i.path != project.constraint?.path {
      record(
        "L", (i.severity == 1 ? "Error · " : "Warning · ") + i.message, "Simulation", i.path, i.line
      )
    }
    if sim.issues.contains(where: { $0.severity == 1 && $0.path != project.constraint?.path }) {
      throw Failure("Simulation check failed")
    }
  }
  if ["synth", "build", "sweep"].contains(action) { try project.checkAssets() }
  var design = try project.analyze(lint: action == "check")
  if action == "pin" {
    try project.assign(arg(4), to: arg(5), design: design)
    design = try project.analyze()
  }
  project.show(design)
  if design.issues.contains(where: { $0.severity == 1 }) && action != "inspect" && action != "pin" {
    throw Failure("Fix project errors first")
  }
  switch action {
  case "instance", "testbench":
    let text = try design.template(
      for: file.path, line: Int(arg(4)) ?? 1, test: action == "testbench")
    for line in text.split(separator: "\n", omittingEmptySubsequences: false).dropLast() {
      record("G", String(line))
    }
  case "synth", "build", "sweep":
    try project.synthesize(route: action != "synth", design: design, sweep: action == "sweep")
  case "board", "inspect", "pin", "check":
    if action == "inspect" { project.reportAssets() }
    record(
      "L",
      "\(project.top) · \(design.hierarchy.count) instances · \(design.issues.count) diagnostics")
  default: throw Failure("Unknown action")
  }
}

do { try main() } catch {
  if arg(1) != "lsp" { record("L", error.localizedDescription) }
  exit(1)
}
