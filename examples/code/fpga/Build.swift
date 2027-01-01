import Foundation

private struct Route {
  let seed: Int
  let dir: URL
  let report: Object
  let success: Bool
  var clocks: [String: [String: Double]] { report["fmax"] as? [String: [String: Double]] ?? [:] }
  var lowestMHz: Double? { clocks.values.compactMap { $0["achieved"] }.min() }
  // With multiple clocks, choose the seed with the best worst timing margin.
  var score: Double {
    clocks.values.compactMap { c -> Double? in
      guard let a = c["achieved"], let t = c["constraint"], t > 0 else { return nil }
      return a / t
    }.min() ?? 1
  }
  var passes: Bool { success && score >= 1 }
}

extension Project {
  func synthesize(route: Bool, design: Design, sweep: Bool = false) throws {
    let project = try configured(for: .synthesis)
    try project.buildFPGA(route: route, design: design, sweep: sweep)
  }

  private func buildFPGA(route: Bool, design: Design, sweep: Bool) throws {
    guard let board, top.isIdentifier else {
      throw Failure("Choose a board and set the design top in fpga.json")
    }
    try prepare()
    _ = try profileBudgets()
    let dashboard = BuildDashboard(project: self, board: board, routing: route)
    let seeds: [Int]
    if sweep, let raw = settings["routingSeeds"] {
      guard let values = raw as? [Int], (1...8).contains(values.count),
        Set(values).count == values.count, values.allSatisfy({ (1...Int(Int32.max)).contains($0) })
      else { throw Failure("routingSeeds must contain 1–8 distinct positive 31-bit integers") }
      seeds = values
    } else if sweep {
      seeds = [1, 2, 3]
    } else {
      // Rebuilding for deployment must not silently discard a better
      // placement chosen by a sweep. A checked-in seed takes priority.
      let raw = settings["routingSeed"] ?? dashboard.previous["seed"] ?? 1
      guard let seed = raw as? Int, (1...Int(Int32.max)).contains(seed)
      else { throw Failure("routingSeed must be a positive 31-bit integer") }
      seeds = [seed]
    }
    let scratch = output.appendingPathComponent(UUID().uuidString, isDirectory: true)
    try fm.createDirectory(at: scratch, withIntermediateDirectories: false)
    defer { try? fm.removeItem(at: scratch) }
    let outputPath = relative(scratch)
    // Dump just the inferred memory declarations before technology mapping
    // removes their original dimensions. This pass does not mutate the netlist.
    let memories = "dump -m -o \(outputPath)/memories.il m:*"
    // Only validated relative paths are interpolated in Yosys commands.
    // Running at the project root preserves relative $readmemh filenames.
    let script: String
    let plugin: [String]
    if board.gowin {
      func quoted(_ file: URL) throws -> String {
        let path = file.path == root.path ? "." : relative(file)
        guard !path.hasPrefix("/"), !path.hasPrefix("-"),
          !path.contains(where: {
            "\"\\$;#*?{}".contains($0) || $0.isNewline || $0.asciiValue == 0
          })
        else { throw Failure("Unsupported character in synthesis path \(path)") }
        return "\"\(path)\""
      }
      let dirs = try includes.map { "-I " + (try quoted($0)) }
      let sources = try files.map(quoted)
      let inputs = (dirs + defines.map { "-D" + $0 } + sources).joined(separator: " ")
      script =
        "read_verilog -sv \(inputs); \(memories); synth_gowin -family gw5a -top \(top) -json \(outputPath)/design.json"
      plugin = []
    } else {
      let target = board.ice ? "ice40" : "ecp5"
      let list = includes.map { "-I" + $0.path } + defines.map { "-D" + $0 } + files.map(\.path)
      guard
        list.allSatisfy({
          !$0.contains("\"") && !$0.contains("\\") && !$0.contains("$") && !$0.contains("\n")
        })
      else { throw Failure("Unsupported character in synthesis path") }
      try list.map { "\"\($0)\"" }.joined(separator: "\n").write(
        to: scratch.appendingPathComponent("inputs.f"), atomically: true, encoding: .utf8)
      script =
        "read_slang --top \(top) -F \(outputPath)/inputs.f; \(memories); synth_\(target) -top \(top) -json \(outputPath)/design.json"
      plugin = ["-m", "slang"]
    }
    _ = try run(
      "yosys", plugin + ["-q", "-p", script], cwd: root, seconds: 900,
      onLine: { line in
        if line.contains("Replacing memory") {
          record("R", "RAM mapped to registers", line)
        }
      })
    func publish(_ file: String, from dir: URL) throws {
      let dest = output.appendingPathComponent(file)
      try Data(contentsOf: dir.appendingPathComponent(file), options: .mappedIfSafe).write(
        to: dest, options: .atomic)
      record("F", file, "Output", dest.path)
    }
    try publish("design.json", from: scratch)
    var summary = try dashboard.synthesis(
      at: scratch.appendingPathComponent("design.json"), design: design)
    var profile = ProfileSnapshot(
      project: self, design: design,
      declarations: scratch.appendingPathComponent("memories.il"))
    try profile.save(project: self)
    if !route {
      try dashboard.save(summary)
      try profile.finish(project: self, summary: summary)
      return
    }
    guard let constraint, constraint.pathExtension.lowercased() == board.ext, exists(constraint),
      !design.pins.isEmpty, design.pins.allSatisfy({ design.assignments[$0] != nil }),
      Set(design.assignments.values).count == design.assignments.count
    else {
      throw Failure("Assign all top-level ports in a .\(board.ext) file before routing")
    }
    let freq = settings["frequencyMHz"] as? Double ?? Double(board.frequency)
    guard freq > 0 && freq.isFinite else { throw Failure("Invalid frequencyMHz") }
    if board.gowin {
      // Some CST writers quote the package ball. The Himbächel parser
      // treats quotes as part of the pin number. Normalize its private
      // input only, leaving the user's constraints and comments intact.
      let cst = try String(contentsOf: constraint, encoding: .utf8).replacingOccurrences(
        of: #"(?m)^([ \t]*IO_LOC\s+"[^"\r\n]+"\s+)"(\w+)"(?=\s*;)"#,
        with: "$1$2", options: .regularExpression)
      try cst.write(
        to: scratch.appendingPathComponent("pins.cst"), atomically: true, encoding: .utf8)
    }
    let router = board.gowin ? "nextpnr-himbaechel" : board.ice ? "nextpnr-ice40" : "nextpnr-ecp5"
    let opts =
      board.gowin
      ? [
        "--device", board.chip, "--vopt", "family=GW5A-25A", "--vopt", "cst=../pins.cst",
      ]
      : [
        "--" + board.chip, "--package", board.package, "--" + board.ext, constraint.path,
      ] + (board.ice ? ["--asc", "top.asc"] : ["--textcfg", "top.config"])
    var best: Route?
    for seed in seeds {
      if cancelled { throw Failure("Stopped") }
      let dir = scratch.appendingPathComponent("seed-\(seed)", isDirectory: true)
      try fm.createDirectory(at: dir, withIntermediateDirectories: false)
      let args =
        opts + [
          "--freq", String(freq), "--json", "../design.json", "--report", "report.json",
          "--write", "routed.json", "--seed", String(seed),
        ]
      let status = try run(router, args, cwd: dir, seconds: 900, allowFailure: true)
      let report = (try? json(dir.appendingPathComponent("report.json")) as? Object) ?? [:]
      let attempt = Route(
        seed: seed, dir: dir, report: report, success: status == 0 && !report.isEmpty)
      let mhz = attempt.lowestMHz.map { String(format: "  %.2f MHz", $0) } ?? ""
      record("R", "Route seed \(seed)", (attempt.passes ? "PASS" : "FAIL") + mhz)
      if let current = best {
        if current.passes && !attempt.passes { continue }
        if current.passes == attempt.passes && !current.report.isEmpty
          && (attempt.report.isEmpty || current.score >= attempt.score)
        {
          continue
        }
      }
      best = attempt
    }
    guard let best, !best.report.isEmpty else {
      throw Failure("No route report. Check the build log.")
    }
    try publish("report.json", from: best.dir)
    record("R", "Selected placement", "Seed \(best.seed)")
    summary["seed"] = best.seed
    dashboard.placement(report: best.report, summary: &summary)
    profile.routed = true
    try dashboard.floorplan(at: best.dir.appendingPathComponent("routed.json"), profile: &profile)
    try profile.save(project: self)
    guard best.passes else {
      throw Failure("No seed passed place and route. Review timing and constraints.")
    }
    if board.gowin {
      let mspi = isMinePGA || settings["mspiAsGPIO"] as? Bool == true
      _ = try run(
        "gowin_pack",
        (mspi ? ["--mspi_as_gpio"] : []) + ["-d", "GW5A-25A", "-o", board.image, "routed.json"],
        cwd: best.dir)
    } else {
      _ = try run(
        board.ice ? "icepack" : "ecppack",
        [board.ice ? "top.asc" : "top.config", board.image], cwd: best.dir)
    }
    try publish(board.image, from: best.dir)
    try dashboard.save(summary)
    try profile.finish(project: self, summary: summary)
  }

  func program(flash: Bool) throws {
    guard let board, !flash || board.gowin else {
      throw Failure("Flash writing requires a Tang Primer 25K")
    }
    let bitstream = output.appendingPathComponent(board.image)
    guard !bitstream.isSymlink, exists(bitstream) else {
      throw Failure("Rebuild before programming")
    }
    if flash && isMinePGA {
      // MinePGA's redundant saves occupy the top 64 KiB of the 8 MiB flash.
      // Conservatively bound the packed input itself, before invoking the loader.
      let length = try bitstream.resourceValues(forKeys: [.fileSizeKey]).fileSize
      guard let length, length > 0 && length <= 0x7F0000 else {
        throw Failure("Image may overlap the MinePGA save region at 0x7F0000. Flash cancelled.")
      }
    }
    let model = board.gowin ? "tangprimer25k" : board.ice ? "ice40_generic" : "ulx3s"
    _ = try run("openFPGALoader", ["-b", model, flash ? "-f" : "-m", board.image], cwd: output)
  }
}
