import Foundation

extension Project {
  func testAction(_ action: String, selection: String) throws {
    switch action {
    case "assets": reportAssets()
    case "regen-rom": try regenerateROMs()
    case "tests", "simulate", "run-test", "run-all", "run-failed", "run-affected", "run-worker",
      "replay-test", "checkpoint":
      let project = try configured(for: .simulation)
      try TestSession(project).perform(action, selection: selection)
    default: throw Failure("Unknown test action")
    }
  }
}

struct SimulationOptions {
  let plusargs: [String]
  let directory: URL?
  let staged: [String]
  let seconds: Int
  let probes: [String]

  init(_ project: Project, _ bench: String) throws {
    let settings = project.settings
    let perBench = settings["testOptions"] as? [String: Object]
    guard settings["testOptions"] == nil || perBench != nil else {
      throw Failure("testOptions must contain objects indexed by testbench module")
    }
    let options = settings.merging(perBench?[bench] ?? [:]) { _, local in local }
    let args = options["plusargs"] as? [String] ?? []
    guard options["plusargs"] == nil || options["plusargs"] is [String],
      args.allSatisfy({
        $0.hasPrefix("+") && !$0.contains("\0") && !$0.hasPrefix("+gyr_stop")
          && !$0.hasPrefix("+gyr_checkpoint")
      })
    else {
      throw Failure(
        "plusargs must be an array of +arguments. +gyr_stop and +gyr_checkpoint are reserved.")
    }
    plusargs = args
    let signals = options["debugSignals"] as? [String] ?? []
    guard options["debugSignals"] == nil || options["debugSignals"] is [String],
      signals.count <= 64,
      signals.allSatisfy({ signal in
        signal.utf8.count <= 512
          && signal.split(separator: ".", omittingEmptySubsequences: false)
            .allSatisfy { String($0).isIdentifier }
      })
    else { throw Failure("debugSignals must contain up to 64 hierarchical signal names") }
    probes = signals
    let timeout = options["simulationTimeout"] as? Int ?? (project.isMinePGA ? 1200 : 180)
    guard options["simulationTimeout"] == nil || options["simulationTimeout"] is Int,
      (1...7200).contains(timeout)
    else {
      throw Failure("simulationTimeout must be 1–7200 seconds")
    }
    seconds = timeout
    if let cwd = options["workingDirectory"] {
      guard let path = cwd as? String else {
        throw Failure("Expected a project-relative workingDirectory")
      }
      directory = path == "." ? project.root : try project.local(path)
      guard !project.isMinePGA else {
        throw Failure("MinePGA uses a private mirror of the project root for simulation")
      }
    } else {
      directory = nil
    }
    guard options["stagedFiles"] == nil || options["stagedFiles"] is [String] else {
      throw Failure("Expected stagedFiles to be an array of project-relative paths")
    }
    staged = options["stagedFiles"] as? [String] ?? []
    if !staged.isEmpty && directory != nil {
      throw Failure("Choose stagedFiles for private runs or workingDirectory for in-place runs")
    }
  }
}

// One session owns the child log callback and the latest result of each
// independent bench. An interrupted run must never be shown as passing.
private final class TestSession {
  let project: Project
  let benches: [TestBench]
  let history: URL
  var results: [String: String]

  init(_ project: Project) {
    self.project = project
    var names = Set<String>()
    var found = [TestBench]()
    for file in project.tests {
      let modules = moduleNames(read(file))
      let stem = file.deletingPathExtension().lastPathComponent
      let candidates = modules.filter {
        $0 == project.tb || $0 == stem || $0.hasPrefix("tb_") || $0.hasSuffix("_tb")
          || $0.hasSuffix("_testbench")
      }
      for name in candidates.isEmpty ? Array(modules.suffix(1)) : candidates {
        if names.insert(name).inserted {
          found.append(TestBench(name, file, mine: project.isMinePGA))
        }
      }
    }
    if project.tb.isIdentifier && !names.contains(project.tb) {
      let file =
        project.files.first(where: { moduleNames(read($0)).contains(project.tb) }) ?? project.source
      found.append(TestBench(project.tb, file, mine: false))
    }
    benches = found
    history = project.output.appendingPathComponent("test-results.json")
    results = (try? json(history, max: 1 << 20) as? [String: String]) ?? [:]
  }

  private func writeHistory() throws {
    try JSONSerialization.data(withJSONObject: results, options: [.prettyPrinted, .sortedKeys])
      .write(to: history, options: .atomic)
  }

  private func report(_ key: String, _ status: String, _ bench: TestBench) {
    let phase = bench.scenarios.first { $0.key == key }
    record("T", phase?.title ?? bench.name, status, key, phase?.line ?? 1)
    if status != "RUN" && status != "READY" {
      results[key] = status
    }
    fflush(stdout)
  }

  func perform(_ action: String, selection: String) throws {
    let child = action == "run-worker"
    if !child {
      for bench in benches {
        for key in [bench.name] + bench.scenarios.map(\.key) {
          report(key, results[key] ?? "READY", bench)
        }
      }
    }
    guard action != "tests" else { return }
    guard !benches.isEmpty else {
      throw Failure("No testbenches. Set tests and testbench in fpga.json.")
    }
    let key = action == "simulate" ? project.preferredTestbench() : selection
    var requested = [(TestBench, String?)]()
    let affected = action == "run-affected"
    let graph = affected ? SimulationDependencies(project) : nil
    let edit =
      (selection.isEmpty
      ? project.source : URL(fileURLWithPath: selection, relativeTo: project.root))
      .resolvingSymlinksInPath().standardizedFileURL
    for b in benches {
      if let graph {
        let options = try SimulationOptions(project, b.name)
        guard
          graph.inputs(b, options).contains(where: {
            $0.resolvingSymlinksInPath().path == edit.path
          })
        else { continue }
        if let signature = try? graph.signature(b, options),
          let previous = SimulationCapture.load(project, b.name, matching: signature),
          previous.complete, previous.simulator == (try project.simulator(for: b))
        {
          record("L", "Unchanged inputs · \(b.name)")
          continue
        }
        requested.append((b, nil))
      } else if action == "run-all" {
        requested.append((b, nil))
      } else if action == "run-failed" {
        let last = b.scenarios.last { results[$0.key]?.hasPrefix("FAIL") == true }
        if results[b.name]?.hasPrefix("FAIL") == true || last != nil {
          requested.append((b, last?.key))
        }
      } else if key == b.name || b.scenarios.contains(where: { $0.key == key }) {
        requested.append((b, key == b.name ? nil : key))
      }
    }
    if requested.isEmpty && (action == "run-failed" || affected) {
      record(
        "L",
        affected
          ? "No changed test dependencies for \(edit.lastPathComponent)"
          : "No failed tests to repeat")
      return
    }
    guard let first = requested.first else {
      throw Failure("Select a testbench or refresh the test list.")
    }
    if action == "replay-test" {
      try replay(first.0, through: first.1)
      return
    }
    let checkpoint =
      action == "checkpoint" ? try SimulationCheckpoint(bench: first.0, target: first.1) : nil
    try project.prepare()
    if child {
      try execute(first.0, target: first.1, showTrace: false, latest: false)
      return
    }
    var jobs = min(4, ProcessInfo.processInfo.activeProcessorCount)
    if let raw = project.settings["simulationJobs"] {
      guard let limit = raw as? Int, (1...8).contains(limit),
        let number = raw as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID()
      else { throw Failure("simulationJobs must be an integer from 1 through 8") }
      jobs = limit
    }
    if requested.count > 1 && jobs > 1 {
      let overrides = project.settings["testOptions"] as? [String: Object]
      if project.settings["workingDirectory"] != nil || project.settings["_debugBreaks"] != nil
        || requested.contains(where: { overrides?[$0.0.name]?["workingDirectory"] != nil })
      {
        jobs = 1
        record("L", "Running serially to isolate in-place files or debug probes")
      }
    }
    var failures = 0
    if requested.count > 1 && jobs > 1 {
      var captures = Set<String>()
      var logBytes = 0
      var running = [String: TestBench]()
      failures = try simulateParallel(
        project: project, requests: requested, jobs: min(jobs, requested.count)
      ) { [self] bench, fields in
        let key = fields[3]
        if fields[0] == "T" {
          guard key == bench.name || bench.scenarios.contains(where: { $0.key == key }) else {
            return
          }
          if fields[2] == "RUN" { running[key] = bench } else { running[key] = nil }
          report(key, fields[2], bench)
        } else if fields[0] == "F" {
          if fields[1] == bench.name + ".vcd" { captures.insert(bench.name) }
          record("F", fields[1], fields[2], key)
        } else if fields[0] == "L" || fields[0] == "A" {
          if logBytes <= 12 << 20 {
            record(fields[0], fields[1], bench.name, key, Int(fields[4]) ?? 1)
            logBytes += fields[1].utf8.count + fields[3].utf8.count + bench.name.utf8.count + 16
            if logBytes > 12 << 20 { record("L", "Parallel test logs truncated at 12 MiB") }
          }
        }
      }
      for (key, bench) in running { report(key, cancelled ? "STOPPED" : "FAIL", bench) }
      try writeHistory()
      if !cancelled, let last = requested.last(where: { captures.contains($0.0.name) }) {
        try project.publishLatest(last.0.name)
      }
    } else {
      for (bench, target) in requested {
        guard !cancelled else { throw Failure("Stopped") }
        do {
          try execute(
            bench, target: checkpoint == nil ? target : nil,
            showTrace: action == "simulate" || action == "run-test" || checkpoint != nil,
            latest: true, checkpoint: checkpoint)
        } catch {
          failures += 1
          record("L", error.localizedDescription, bench.name, bench.file.path)
        }
        try writeHistory()
      }
    }
    if cancelled { throw Failure("Stopped") }
    if failures > 0 { throw Failure("\(failures) of \(requested.count) test runs failed") }
    record("L", "\(requested.count) test runs passed")
  }

  private func replay(_ bench: TestBench, through target: String?) throws {
    let options = try SimulationOptions(project, bench.name)
    let inputs = try SimulationDependencies(project).signature(bench, options)
    let trace = try project.local(".gyr/fpga/" + bench.name + ".vcd")
    guard let capture = SimulationCapture.load(project, bench.name, matching: inputs),
      let hash = capture.trace, !trace.isSymlink,
      (try? SimulationDigest.checksum(trace)) == hash
    else {
      throw Failure("No current recording. Run the selected test to capture these inputs.")
    }
    let tick: UInt64
    if let target {
      guard let start = capture.starts[target] else {
        throw Failure("The latest recording did not reach \(target). Run this scenario first.")
      }
      tick = start
    } else {
      guard capture.complete else {
        throw Failure("Only a partial recording exists. Select a recorded scenario.")
      }
      tick = 0
    }
    record(
      "L", "Replaying the recorded trace for \(target ?? bench.name). No simulator was started.")
    try waveform(trace)
    record("r", String(tick), target ?? bench.name, trace.path)
  }

  private func execute(
    _ bench: TestBench, target: String?, showTrace: Bool, latest: Bool,
    checkpoint: SimulationCheckpoint? = nil
  ) throws {
    let name = bench.name
    let started = ProcessInfo.processInfo.systemUptime
    let full = target == nil || target == bench.scenarios.last?.key
    var active: String?
    var reached = false
    var passed = false
    var simulatorError = false
    var starts = [String: UInt64]()
    func duration() -> String {
      String(format: "%.2f s", ProcessInfo.processInfo.systemUptime - started)
    }
    report(name, "RUN", bench)
    if let target {
      record("L", "Replaying setup and prerequisite checks through \(target)")
    }
    do {
      let metadata = SimulationCapture.url(project, name)
      if exists(metadata) {
        guard !metadata.isSymlink,
          try metadata.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true
        else { throw Failure("Invalid recording metadata for \(name)") }
        try fm.removeItem(at: metadata)
      }
      let options = try SimulationOptions(project, name)
      let inputs = try? SimulationDependencies(project).signature(bench, options)
      let simulator = try project.simulator(for: bench, live: checkpoint != nil)
      let trace = try project.runBench(
        bench, through: target, options: options, simulator: simulator, showTrace: showTrace,
        latest: latest,
        checkpoint: checkpoint
      ) { [self] line in
        if line.hasPrefix("GYR_START ") {
          let fields = line.split(separator: " ")
          guard fields.count == 3 else { return }
          let id = String(fields[1])
          guard bench.scenarios.contains(where: { $0.key == id }) else { return }
          starts[id] = UInt64(fields[2])
          if let active { report(active, simulatorError ? "FAIL" : "PASS", bench) }
          active = id
          report(id, "RUN", bench)
        } else if line.hasPrefix("GYR_PAUSE ") || line.hasPrefix("GYR_RESUME ") {
          checkpoint?.report(line)
        } else if let target, line == "GYR_REACHED " + target {
          reached = true
        } else if line.hasPrefix("PASS: " + name) {
          passed = true
        } else if line.hasPrefix("ERROR:") || line.hasPrefix("FATAL:") || line.hasPrefix("FAIL:") {
          simulatorError = true
        }
      }
      if cancelled { throw Failure("Stopped") }
      guard !simulatorError else { throw Failure("\(name) reported a simulation error") }
      if !bench.scenarios.isEmpty {
        guard full ? passed && active == bench.scenarios.last?.key : reached && active == target
        else {
          throw Failure("Simulation ended before the requested checks completed")
        }
      }
      if let inputs, let after = try? SimulationDependencies(project).signature(bench, options),
        inputs == after
      {
        let capture = SimulationCapture(
          inputs: inputs, complete: full, starts: starts,
          trace: try trace.map(SimulationDigest.checksum), simulator: simulator)
        try JSONEncoder().encode(capture).write(to: metadata, options: .atomic)
      }
      if let active { report(active, "PASS", bench) }
      if full {
        report(name, "PASS · " + duration(), bench)
      } else {
        report(name, "PARTIAL · " + duration(), bench)
      }
    } catch {
      let outcome = cancelled ? "STOPPED" : "FAIL"
      if let active { report(active, outcome, bench) }
      if let target, target != active && !cancelled {
        report(target, "SKIP · prerequisite failed", bench)
      }
      report(name, outcome + " · " + duration(), bench)
      throw error
    }
  }
}

extension Project {
  fileprivate func publishLatest(_ name: String) throws {
    let trace = output.appendingPathComponent(name + ".vcd")
    let last = output.appendingPathComponent("wave.vcd")
    try Data(contentsOf: trace, options: .mappedIfSafe).write(to: last, options: .atomic)
    record("F", "wave.vcd", "Output", last.path)
    let counters = output.appendingPathComponent(name + ".coverage.dat")
    try publishCoverageFile(exists(counters) ? counters : nil, as: "wave")
  }

  private func publishCoverageFile(_ data: URL?, as name: String) throws {
    let path = output.appendingPathComponent(name + ".coverage.dat")
    if let data, !data.isSymlink,
      try data.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true
    {
      try Data(contentsOf: data, options: .mappedIfSafe).write(to: path, options: .atomic)
    } else {
      try removeOldProduct(path)
    }
  }

  private func removeOldProduct(_ path: URL) throws {
    if exists(path), !path.isSymlink,
      try path.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true
    {
      try fm.removeItem(at: path)
    }
  }

  fileprivate func simulator(for bench: TestBench, live: Bool = false) throws -> String {
    if live || settings["_debugBreaks"] != nil { return "iverilog" }
    return try fastSimulation(bench: bench) ? "verilator" : "iverilog"
  }

  fileprivate func runBench(
    _ bench: TestBench, through target: String?, options: SimulationOptions, simulator tool: String,
    showTrace: Bool,
    latest: Bool, checkpoint: SimulationCheckpoint?, onLine: @escaping (String) -> Void
  ) throws -> URL? {
    let name = bench.name
    let debug = settings["_debugBreaks"] != nil
    let useVerilator = tool == "verilator"
    var config = self
    config.settings.merge((settings["testOptions"] as? [String: Object])?[name] ?? [:]) { _, new in
      new
    }
    let coverage = debug ? false : try config.diagnosticOption("coverageEnabled", default: false)
    if coverage && options.directory != nil {
      throw Failure("Use stagedFiles instead of workingDirectory when collecting coverage")
    }
    let cacheEnabled = try config.diagnosticOption("simulationCache", default: true)
    guard name.isIdentifier else { throw Failure("Invalid testbench name") }
    // A private, space-free compilation directory also accommodates Verilator's Makefile.
    let scratch = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
    try fm.createDirectory(at: scratch, withIntermediateDirectories: false)
    defer { try? fm.removeItem(at: scratch) }
    let working = options.directory ?? scratch
    var plus = options.plusargs
    var testFiles = tests
    var staged = options.staged
    if isMinePGA {
      try checkAssets()
      staged += ["mc_join_rom", "mc_gen_rom", "mc_health_rom", "mc_throw_rom"].map {
        "src/" + $0 + ".hex"
      }
      try stageReferenceFiles(for: name, in: scratch)
      testFiles = [
        try bench.instrument(
          in: scratch, verilator: useVerilator, debugSignals: options.probes,
          checkpoint: checkpoint)
      ]
      if let target { plus.append("+gyr_stop=" + target) }
      if name == "tb_mc_server" {
        if !plus.contains(where: { $0.hasPrefix("+worldref=") }) {
          plus.append("+worldref=build/world_r1_25565.hex")
        }
        if !plus.contains(where: { $0.hasPrefix("+txdump=") }) {
          plus.append("+txdump=join_tx.hex")
        }
      }
    }
    for path in Set(staged) {
      let src = try local(path)
      let dest = scratch.appendingPathComponent(relative(src)).standardizedFileURL
      let info = try src.resourceValues(forKeys: [.isRegularFileKey])
      guard !src.isSymlink, info.isRegularFile == true, dest.path.hasPrefix(scratch.path + "/")
      else {
        throw Failure("Invalid staged file \(path)")
      }
      try fm.createDirectory(
        at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
      try fm.copyItem(at: src, to: dest)
    }
    var designFiles = try debugSources(in: scratch)
    if coverage && !useVerilator {
      designFiles = try designFiles.map { try instrumentCoverage(file: $0, scratch: scratch) }
    }
    let image = scratch.appendingPathComponent(useVerilator ? "obj_dir/sim" : "sim")
    var flags = ["-g2012", "-s", name, "-o", "sim"]
    if useVerilator {
      let plan = try verilatorPlan(
        bench: bench, testFiles: testFiles, scratch: scratch, plusargs: plus)
      testFiles = plan.files
      plus = plan.plusargs
      flags =
        [
          "--binary", "-j", latest ? "4" : "2", "--timing", "--trace", "--assert", "--top-module",
          name, "-o", "sim",
        ] + plan.compileArgs
    }
    flags += includes.map { "-I" + $0.path } + defines.map { "-D" + $0 }
    let units = designFiles + testFiles
    func cacheEntry() -> SimulationCache? {
      guard cacheEnabled && !debug && !coverage else { return nil }
      return SimulationCache(
        self, bench: name, scratch: scratch, tool: tool, flags: flags, files: units)
    }
    let cache = cacheEntry()
    if cache?.restore(image) == true {
      record("L", "Compilation cache hit · \(name) · \(tool)")
    } else {
      _ = try run(tool, flags + units.map(\.path), cwd: scratch, seconds: useVerilator ? 600 : 180)
      // Avoid caching an image under the old key if sources changed mid-build.
      if let cache, cache.signature == cacheEntry()?.signature { cache.save(image) }
    }
    if !useVerilator { plus.insert(image.path, at: 0) }
    if let checkpoint {
      record(
        "L",
        "Live Icarus session · pause before \(checkpoint.first.key) · \(options.seconds) s including pauses"
      )
      plus.insert("-N", at: 0)
      plus.append("+gyr_checkpoint=" + checkpoint.first.key)
    }
    let start = Date()
    let status = try run(
      useVerilator ? image.path : "vvp", plus, cwd: working, seconds: options.seconds,
      allowFailure: true, interactive: checkpoint != nil, onLine: onLine)
    let data = scratch.appendingPathComponent("coverage.dat")
    try publishCoverageFile(coverage && exists(data) ? data : nil, as: name)
    if coverage && !exists(data) { record("L", "No coverage counters emitted by \(name)") }
    if isMinePGA && name == "tb_mc_server" {
      for (input, file) in [
        ("join_tx.hex", "join_tx.hex"), ("join_tx.times", "join_tx.times"),
        ("gyr-events.txt", "world-events.txt"),
      ] {
        let path = scratch.appendingPathComponent(input)
        let bytes = exists(path) && !path.isSymlink ? try Data(contentsOf: path) : Data()
        try bytes.write(to: output.appendingPathComponent(file), options: .atomic)
      }
    }
    // Ignore stale captures in a configured in-place working directory.
    let candidates = try fm.contentsOfDirectory(
      at: working, includingPropertiesForKeys: [.contentModificationDateKey, .isRegularFileKey]
    )
    .filter { url in
      guard url.pathExtension.lowercased() == "vcd", !url.isSymlink,
        let info = try? url.resourceValues(forKeys: [
          .contentModificationDateKey, .isRegularFileKey,
        ])
      else { return false }
      return info.isRegularFile == true && (info.contentModificationDate ?? .distantPast) >= start
    }.sorted { $0.path < $1.path }
    var published: URL?
    if let trace = candidates.first {
      let bytes = try Data(contentsOf: trace, options: .mappedIfSafe)
      let named = output.appendingPathComponent(name + ".vcd")
      try bytes.write(to: named, options: .atomic)
      record("F", named.lastPathComponent, "Simulation", named.path)
      published = named
      if latest { try publishLatest(name) }
      if showTrace { try waveform(output.appendingPathComponent("wave.vcd")) }
    } else {
      // Avoid merging fresh coverage counters with an earlier waveform.
      try removeOldProduct(output.appendingPathComponent(name + ".vcd"))
      if latest {
        try removeOldProduct(output.appendingPathComponent("wave.vcd"))
        try publishCoverageFile(coverage && exists(data) ? data : nil, as: "wave")
      }
      record("L", "No trace. Add $dumpfile(\"wave.vcd\") and $dumpvars to the testbench.")
    }
    if status != 0 { throw Failure("Simulation failed (exit \(status))") }
    return published
  }
}
