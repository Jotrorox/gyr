import Foundation

// Only opt-in Icarus simulations receive modified copies of design sources.
// Evaluate each procedural if condition in place, exactly once. Its boolean
// value (including X) flows through the probe unchanged. A final block writes
// compact hit masks just once, even in a multi-million-cycle simulation.
private struct CoverageProbes {
  let source: StateSource
  let bytes: [UInt8]
  private(set) var points = [String]()

  init(_ source: StateSource, _ bytes: [UInt8]) {
    self.source = source
    self.bytes = bytes
  }

  private func text(_ index: Int) -> String {
    source.tokens.indices.contains(index) ? source.tokens[index].text : ""
  }

  private func position(_ i: Int) -> Int { source.tokens[i].offset }

  private func string(_ i: Int, _ j: Int) -> String {
    String(decoding: bytes[position(i)..<position(j)], as: UTF8.self)
  }

  private func endGroup(_ first: Int, before stop: Int) -> Int? {
    var depth = 0
    for i in first..<stop {
      switch text(i) {
      case "(", "[", "{": depth += 1
      case ")", "]", "}":
        depth -= 1
        if depth == 0 { return i }
      default: break
      }
    }
    return nil
  }

  private mutating func wrap(_ code: String, kind: String, start: Int, end: Int) -> String {
    let n = points.count
    let label = string(start, end).split(whereSeparator: \.isWhitespace).joined(separator: " ")
      .prefix(96).replacingOccurrences(of: "\\", with: "\\\\")
      .replacingOccurrences(of: "\"", with: "\\\"").replacingOccurrences(of: "%", with: "%%")
    points.append("GYR1 \(source.module) \(source.tokens[start].line) \(n) \(kind) %0d \(label)")
    return "__gyr_cover(\(n), !(!(\(code))))"
  }

  // Split logical conjunctions and disjunctions without changing grouping,
  // casts or the width of arithmetic subexpressions. Ternaries stay intact.
  private mutating func conditions(_ first: Int, _ stop: Int, _ depth: Int = 0) -> String {
    if depth > 16 { return string(first, stop) }
    var i = first
    var parts = [(Int, Int)]()
    var start = first
    while i < stop {
      let op = text(i)
      if ["(", "[", "{"].contains(op), let close = endGroup(i, before: stop) {
        if i == first && close == stop - 1 {
          return string(i, i + 1) + conditions(i + 1, close, depth + 1) + string(close, stop)
        }
        i = close + 1
      } else if op == "?" {
        parts.removeAll()
        break
      } else if (op == "&" || op == "|") && text(i + 1) == op && position(i + 1) == position(i) + 1
      {
        parts.append((start, i))
        i += 2
        start = i
      } else {
        i += 1
      }
    }
    if parts.isEmpty { return wrap(string(first, stop), kind: "C", start: first, end: stop) }
    parts.append((start, stop))
    var code = ""
    var prev = first
    for (a, b) in parts {
      code += string(prev, a)
      code += conditions(a, b, depth + 1)
      prev = b
    }
    return code
  }

  mutating func insertions() throws -> [(Range<Int>, String)] {
    let tokens = source.tokens
    guard source.module.isIdentifier, !tokens.contains(where: { $0.text.hasPrefix("__gyr_cov") })
    else { return [] }
    var edits = [(Range<Int>, String)]()
    var active = false
    var level = 0
    var function = false
    for i in tokens.indices {
      switch text(i) {
      case "function": function = true
      case "endfunction": function = false
      case "always_ff", "always_comb", "always_latch", "always", "initial", "task":
        active = true
        level = text(i) == "task" ? 1 : 0
      case "endtask": active = false
      case "case", "casez", "casex", "begin":
        if active { level += 1 }
      case "end", "endcase":
        if active { level -= 1 }
        fallthrough
      case ";":
        if level <= 0 && text(i + 1) != "else" { active = false }
      case "if":
        guard active && !function, text(i + 1) == "(",
          let end = endGroup(i + 1, before: min(i + 1024, tokens.count)), i + 2 < end
        else { continue }
        let raw = string(i + 2, end)
        // Avoid rewriting preprocessor expressions or string literals (which
        // are deliberately omitted by the state scanner).
        if raw.contains("\u{60}") || raw.contains("\"") || raw.contains("\\")
          || raw.contains("//") || raw.contains("/*") || raw.contains("++") || raw.contains("--")
          || bytes[(position(i + 1) + 1)..<position(i + 2)].contains(where: { $0 > 32 })
        {
          continue
        }
        let terms = conditions(i + 2, end)
        let wrapped = wrap(terms, kind: "B", start: i + 2, end: end)
        edits.append((position(i + 2)..<position(end), wrapped))
        guard points.count <= 8192 else {
          throw Failure("More than 8192 coverage points in \(source.module)")
        }
      default: break
      }
    }
    guard !points.isEmpty else { return [] }
    let writes = points.enumerated().map { index, point in
      "$fdisplay(__gyr_cov_fd, \"\(point)\", __gyr_cov_bits[\(index)]);"
    }.joined(separator: "\n")
    let helper = """
      bit [2:0] __gyr_cov_bits [0:\(points.count-1)];
      function automatic logic __gyr_cover(input integer idx, input logic value);
        case (value)
          1'b0: __gyr_cov_bits[idx][0] = 1'b1;
          1'b1: __gyr_cov_bits[idx][1] = 1'b1;
          default: __gyr_cov_bits[idx][2] = 1'b1;
        endcase
        __gyr_cover = value;
      endfunction
      integer __gyr_cov_fd;
      final begin
        __gyr_cov_fd = $fopen("coverage.dat", "a");
        if (__gyr_cov_fd) begin
          \(writes)
          $fclose(__gyr_cov_fd);
        end
      end
      """
    edits.append(
      (source.endOffset..<source.endOffset, helper.replacingOccurrences(of: "\n", with: " ") + " "))
    return edits
  }
}

extension Project {
  func instrumentCoverage(file: URL, scratch: URL) throws -> URL {
    let handle = try FileHandle(forReadingFrom: file)
    defer { try? handle.close() }
    let bytes = Array(try handle.read(upToCount: (8 << 20) + 1) ?? Data())
    guard bytes.count <= 8 << 20 else { throw Failure("Coverage sources may be up to 8 MiB each") }
    var position = 0
    var result = Data()
    for module in try StateSource.modules(file, bytes: bytes) {
      var probes = CoverageProbes(module, bytes)
      for (range, code) in try probes.insertions() {
        guard range.lowerBound >= position, range.upperBound <= bytes.count else {
          throw Failure("Coverage source changed during instrumentation. Rerun the simulation.")
        }
        result.append(contentsOf: bytes[position..<range.lowerBound])
        result.append(contentsOf: code.utf8)
        position = range.upperBound
      }
    }
    guard position != 0 else { return file }
    result.append(contentsOf: bytes[position...])
    let copy = scratch.appendingPathComponent(
      "coverage-\(files.firstIndex(of: file) ?? 0)-" + file.lastPathComponent)
    let name = file.path.replacingOccurrences(of: "\\", with: "\\\\")
      .replacingOccurrences(of: "\"", with: "\\\"")
    var output = Data("\u{60}line 1 \"\(name)\" 0\n".utf8)
    output.append(result)
    try output.write(to: copy, options: .atomic)
    return copy
  }
}

private enum Metric: String, CaseIterable {
  case branch = "Branch"
  case condition = "Condition"
  case toggle = "Toggle"
  case state = "FSM states"
  case edge = "FSM transitions"
}

// Unknown bins are excluded from both the numerator and denominator.
// Unrecorded signals, a truncated capture or an X/Z value must not create
// a spurious uncovered path or a green coverage mark.
private struct Bins: Codable, Equatable {
  var hits = 0
  var total = 0
  var unknown = 0
  var status: String {
    if total == 0 { return "UNKNOWN" }
    if hits == 0 { return "MISS" }
    if hits < total || unknown > 0 { return "PARTIAL" }
    return "HIT"
  }
  var label: String {
    let fraction = total == 0 ? "" : "\(hits)/\(total)"
    return [fraction, unknown == 0 ? "" : "\(unknown) unknown"].filter { !$0.isEmpty }.joined(
      separator: " · ")
  }
  static func += (a: inout Bins, b: Bins) {
    a.hits += b.hits
    a.total += b.total
    a.unknown += b.unknown
  }
  static func observed(_ yes: Bool, limited: Bool = false) -> Bins {
    if !yes && limited { return Bins(unknown: 1) }
    return Bins(hits: yes ? 1 : 0, total: 1)
  }
}

private struct CoveragePoint {
  let metric: Metric
  let module: String
  let label: String
  let file: String
  let line: Int
  let count: Bins
  var hint = ""
}

private struct CoverageReport {
  var points = [CoveragePoint]()
  var notes = [String]()
  var engine = "Trace"
  var truncated = false
  var traceRoot: String?

  mutating func add(_ point: CoveragePoint) {
    if points.count < 60000 { points.append(point) } else { truncated = true }
  }

  mutating func counters(_ file: URL, sources: [StateSource], project: Project) throws {
    let meta = try file.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey])
    guard meta.isRegularFile == true, !file.isSymlink, let bytes = meta.fileSize, bytes <= 32 << 20
    else {
      throw Failure("Expected a regular coverage file up to 32 MiB")
    }
    let raw = try String(contentsOf: file, encoding: .utf8)
    let byName = Dictionary(grouping: sources, by: \.module)
    if raw.hasPrefix("GYR1 ") {
      engine = "Icarus"
      // Multiple instances execute the same probe independently. Union
      // their outcomes rather than counting a source branch twice.
      var masks = [String: Int]()
      var rows = [String: (String, Int, Metric, String)]()
      for row in raw.split(separator: "\n") {
        let p = row.split(separator: " ", maxSplits: 6)
        guard p.count == 7, p[0] == "GYR1", let line = Int(p[2]), line > 0,
          let mask = Int(p[5]), (0...7).contains(mask), p[4] == "C" || p[4] == "B"
        else {
          throw Failure("Invalid Icarus counters. Re-run the simulation.")
        }
        let key = "\(p[1]).\(p[3])"
        masks[key, default: 0] |= mask
        rows[key] = (String(p[1]), line, p[4] == "C" ? .condition : .branch, String(p[6]))
        if masks.count > 60000 { throw Failure("More than 60000 source coverage points") }
      }
      for (key, tuple) in rows {
        let (module, line, metric, label) = tuple
        guard let source = byName[module]?.first else { continue }
        let mask = masks[key] ?? 0
        let hit = (mask & 3).nonzeroBitCount
        let unknown = mask & 4 == 0 ? 0 : 2 - hit
        let missing = ["false and true", "true", "false", ""][mask & 3]
        add(
          CoveragePoint(
            metric: metric, module: module, label: label, file: source.file.path, line: line,
            count: Bins(hits: hit, total: 2 - unknown, unknown: unknown),
            hint: unknown == 0 && hit < 2 ? "Exercise \(label) as \(missing)" : ""))
      }
    } else if raw.hasPrefix("# SystemC::Coverage") {
      engine = "Verilator"
      let kinds: [String: Metric] = [
        "branch": .branch, "expr": .condition, "toggle": .toggle, "fsm_state": .state,
        "fsm_arc": .edge,
      ]
      var paths = [String: String]()
      var hits = [String: Bool]()
      var labels = [String: (Metric, String, String, String, Int)]()
      for row in raw.split(separator: "\n") where row.hasPrefix("C '") {
        guard let last = row.lastIndex(of: "'"), row.distance(from: row.startIndex, to: last) > 2,
          let amount = UInt64(row[row.index(after: last)...].trimmingCharacters(in: .whitespaces))
        else { throw Failure("Malformed Verilator coverage counter") }
        var attrs = [String: String]()
        for token in row[..<last].split(separator: "\u{1}") {
          let pair = token.split(separator: "\u{2}", maxSplits: 1)
          if pair.count == 2 { attrs[String(pair[0])] = String(pair[1]) }
        }
        guard let file = attrs["f"], let line = Int(attrs["l"] ?? ""), line > 0,
          let metric = kinds[attrs["t"] ?? ""]
        else { continue }
        if paths[file] == nil {
          let path = URL(fileURLWithPath: file, relativeTo: project.root).standardizedFileURL
            .resolvingSymlinksInPath().path
          paths[file] = project.files.first(where: { $0.path == path })?.path ?? ""
        }
        // Coverage files may name bench sources or arbitrary external paths.
        guard let path = paths[file], !path.isEmpty else { continue }
        let label = String((attrs["o"] ?? "point").prefix(150))
        let page = attrs["page"]?.split(separator: "/").last.map(String.init)
        let module = page ?? sources.first(where: { $0.file.path == path })?.module ?? "RTL"
        let key = [path, module, String(line), attrs["n"] ?? "", metric.rawValue, label].joined(
          separator: "\t")
        labels[key] = (metric, module, label, path, line)
        hits[key] = amount > 0 || hits[key] == true
        if hits.count > 60000 {
          truncated = true
          break
        }
      }
      for (key, tuple) in labels {
        let (metric, module, label, path, line) = tuple
        add(
          CoveragePoint(
            metric: metric, module: module, label: label, file: path, line: line,
            count: .observed(hits[key] == true), hint: "Exercise \(module) line \(line) · \(label)")
        )
      }
    } else {
      throw Failure("Unknown coverage data. Rerun with coverageEnabled set to true.")
    }
  }

  private func toggle(_ history: String, width: Int, limited: Bool) -> (Bins, String) {
    var previous = [UInt8](repeating: 0, count: width)
    var directions = previous
    var uncertain = [Bool](repeating: false, count: width)
    for sample in history.split(separator: " ") {
      guard let sep = sample.firstIndex(of: "=") else { continue }
      let bits = sample[sample.index(after: sep)...].utf8
      guard bits.count == width else { continue }
      for (i, bit) in bits.enumerated() {
        if bit == 48 || bit == 49 {
          if previous[i] != 0 && previous[i] != bit { directions[i] |= (bit == 49 ? 1 : 2) }
          previous[i] = bit
        } else {
          if previous[i] != 0 { uncertain[i] = true }
          previous[i] = 0
        }
      }
    }
    var counts = Bins()
    var gaps = [String]()
    for i in 0..<width {
      let missing = directions[i] ^ 3
      let hit = directions[i].nonzeroBitCount
      let unknown = limited || uncertain[i] || previous[i] == 0 ? 2 - hit : 0
      counts += Bins(hits: hit, total: 2 - unknown, unknown: unknown)
      if missing != 0 && unknown == 0 && gaps.count < 4 {
        let index = width > 1 ? "[\(width-i-1)]" : ""
        gaps.append(index + ["", "↑", "↓", "↕"][Int(missing)])
      }
    }
    return (counts, gaps.joined(separator: " "))
  }

  mutating func waveform(_ wave: WaveRecording, sources: [StateSource], project: Project) throws {
    let locations = StateSource.locations(sources)
    let design = sources.filter { project.files.contains($0.file) }
    var scopes = [String: String]()
    for item in design {
      for path in locations[item.module] ?? [] { scopes[path] = item.module }
      scopes[item.module] = item.module
    }
    let useRecordedToggles = !points.contains { $0.metric == .toggle }
    let nativeFSMs = Set(points.filter { $0.metric == .edge }.map(\.module))
    var bindings = [String: [Int]]()
    var seen = Set<String>()
    for (index, entry) in wave.entries.enumerated() {
      if cancelled { throw Failure("Cancelled") }
      var parts = entry.name.split(separator: ".").map(String.init)
      // $dumpvars without a depth can also record the Icarus probe's
      // temporary descriptor. Keep instrumentation out of design metrics.
      guard let leaf = parts.popLast(), !leaf.hasPrefix("__gyr_cov") else { continue }
      let path = parts.joined(separator: ".")
      let stripped = parts.first == "TOP" ? parts.dropFirst().joined(separator: ".") : path
      let ordinal = leaf == "gyr_play_st" && project.isMinePGA
      let module = ordinal ? "mc_play" : scopes[stripped] ?? scopes[path]
      guard let module, let item = design.first(where: { $0.module == module }) else { continue }
      if traceRoot == nil { traceRoot = stripped.split(separator: ".").first.map(String.init) }
      bindings[module + "." + (ordinal ? "st" : leaf), default: []].append(index)
      guard useRecordedToggles, !ordinal, entry.width > 0 else { continue }
      let (counts, gaps) = toggle(entry.history, width: entry.width, limited: wave.limited)
      let line = item.tokens.first(where: { $0.text == leaf })?.line ?? item.tokens.first?.line ?? 1
      add(
        CoveragePoint(
          metric: .toggle, module: module, label: entry.name, file: item.file.path,
          line: line, count: counts, hint: gaps.isEmpty ? "" : "Drive \(entry.name) \(gaps)"))
    }
    for source in design where !nativeFSMs.contains(source.module) {
      for machine in source.machines() {
        if cancelled { throw Failure("Cancelled") }
        let name = source.module + "." + machine.signal
        guard seen.insert(name).inserted else { continue }
        guard let indices = bindings[name], !indices.isEmpty else {
          notes.append("Capture \(name) to measure state transitions")
          continue
        }
        var stateIndex = [UInt64: Int]()
        for (i, state) in machine.states.enumerated() { stateIndex[state.value] = i }
        var visited = Set<Int>()
        var crossed = Set<Int>()
        var partial = wave.limited
        let n = machine.states.count
        for index in indices {
          let entry = wave.entries[index]
          let oneHot = machine.oneHot && !entry.name.hasSuffix(".gyr_play_st")
          var prev: Int?
          for sample in entry.history.split(separator: " ") {
            guard let sep = sample.firstIndex(of: "=") else { continue }
            let bits = sample[sample.index(after: sep)...]
            var code: UInt64?
            if oneHot {
              if let pos = bits.firstIndex(of: "1"), bits.allSatisfy({ $0 == "0" || $0 == "1" }),
                !bits[bits.index(after: pos)...].contains("1")
              {
                code = UInt64(bits.distance(from: pos, to: bits.endIndex) - 1)
              }
            } else {
              code = UInt64(bits, radix: 2)
            }
            guard let value = code, let state = stateIndex[value] else {
              if prev != nil { partial = true }
              prev = nil
              continue
            }
            visited.insert(state)
            if let prev, prev != state { crossed.insert(prev * n + state) }
            prev = state
          }
        }
        partial = partial || visited.isEmpty
        var staticCount = 0
        var matched = 0
        for (i, state) in machine.states.enumerated() {
          add(
            CoveragePoint(
              metric: .state, module: source.module, label: state.name, file: source.file.path,
              line: state.line, count: .observed(visited.contains(i), limited: partial),
              hint: "Drive \(machine.signal) to \(state.name)"))
          for (target, line) in machine.edges[i] ?? [:]
          where target != i && machine.states.indices.contains(target) {
            let yes = crossed.contains(i * n + target)
            staticCount += 1
            if yes { matched += 1 }
            let label = state.name + " → " + machine.states[target].name
            let advice: String
            switch (source.module, state.name, machine.states[target].name) {
            case ("mc_play", "S_BR1", "S_EM_WAIT"):
              advice = "Fill the block-change table, then break an untracked block"
            case ("mc_play", "S_PL_PAL", "S_PL_SLOT"):
              advice = "Place a block outside the height range and verify the inventory slot"
            case ("mc_play", "S_FW1", "S_FRET"):
              advice = "Queue a water write with a full change table and no entry"
            case ("mc_play", "S_GF_CH", "S_IDLE"):
              advice = "Trigger a falling block at the world height limit"
            default:
              advice = "Exercise \(label) and check the branch guard"
            }
            add(
              CoveragePoint(
                metric: .edge, module: source.module, label: label, file: source.file.path,
                line: line,
                count: .observed(yes, limited: partial), hint: advice))
          }
        }
        let detail =
          "\(visited.count)/\(n) states · \(matched)/\(staticCount) direct transitions · \(crossed.count-matched) additional observed"
        record(
          "c", "FSM · \(name)", partial ? detail + " · partial trace" : detail, source.file.path,
          machine.states[0].line)
      }
    }
  }
}

private struct CoverageSnapshot: Codable, Equatable {
  let revision: String
  let engine: String
  let totals: [String: Bins]
}

extension CoverageReport {
  func publish(_ project: Project, trace: URL) throws {
    let sorted = points.sorted {
      ($0.file, $0.line, $0.metric.rawValue, $0.label) < (
        $1.file, $1.line, $1.metric.rawValue, $1.label
      )
    }
    var totals = [String: Bins]()
    var modules = [String: [String: Bins]]()
    var marks = [String: [Int: Bins]]()
    let stamps = [trace, trace.deletingPathExtension().appendingPathExtension("coverage.dat")]
      .compactMap {
        try? $0.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate
      }
    let stale = Set(
      project.files.compactMap { file -> String? in
        guard let recorded = stamps.min(),
          let changed = try? file.resourceValues(forKeys: [.contentModificationDateKey])
            .contentModificationDate,
          changed > recorded
        else { return nil }
        return file.path
      })
    for p in sorted {
      totals[p.metric.rawValue, default: Bins()] += p.count
      modules[p.module, default: [:]][p.metric.rawValue, default: Bins()] += p.count
      if !stale.contains(p.file) { marks[p.file, default: [:]][p.line, default: Bins()] += p.count }
    }
    var revision = "working tree"
    if exists(project.root.appendingPathComponent(".git")) {
      _ = try? run(
        "/usr/bin/git", ["rev-parse", "--short", "HEAD"], cwd: project.root, seconds: 4,
        allowFailure: true
      ) { line in
        if !line.isEmpty && line.utf8.count <= 64 && line.allSatisfy(\.isHexDigit) {
          revision = line
        }
      }
    }
    let name = trace.deletingPathExtension().lastPathComponent
    let stem = name == "wave" ? traceRoot ?? name : name
    let snapshot = CoverageSnapshot(revision: revision, engine: engine, totals: totals)
    let baseline = project.output.appendingPathComponent("coverage.json")
    var last = [String: [CoverageSnapshot]]()
    if !baseline.isSymlink, exists(baseline),
      let size = try? baseline.resourceValues(forKeys: [.fileSizeKey]).fileSize, size <= 1 << 20,
      let previous = try? JSONDecoder().decode(
        [String: [CoverageSnapshot]].self, from: Data(contentsOf: baseline))
    {
      last = previous
    }
    let key = project.top + "/" + stem
    // Keep deltas stable when the same coverage view is refreshed.
    let history = last[key] ?? []
    let old = history.last { $0.engine == engine && $0 != snapshot }
    record("c", "Summary · \(stem)", "\(engine) · \(revision) · \(modules.count) modules")
    if !stale.isEmpty {
      record(
        "c", "Unknown · stale source",
        "Rerun the simulation. Gutter hidden for \(stale.count) files newer than the capture.")
    }
    if truncated {
      record("c", "Unknown · partial report", "Coverage point limit reached. Narrow the capture.")
    }
    for metric in Metric.allCases {
      guard let now = totals[metric.rawValue] else { continue }
      record("c", "Summary · \(metric.rawValue)", now.label + " · \(now.total-now.hits) missed")
      if stale.isEmpty, let old, let prev = old.totals[metric.rawValue], prev != now {
        record(
          "c", "Delta · \(metric.rawValue)",
          "\(prev.label) → \(now.label) · \(old.revision) → \(revision)")
      }
    }
    if totals[Metric.branch.rawValue] == nil {
      record(
        "c", "Unknown · branch and condition coverage",
        "Set coverageEnabled to true in fpga.json and rerun the test")
    }
    for name in modules.keys.sorted() {
      let label = Metric.allCases.compactMap { metric in
        modules[name]?[metric.rawValue].map { metric.rawValue + " " + $0.label }
      }.joined(separator: " · ")
      if let first = sorted.first(where: { $0.module == name }) {
        record("c", "Module · " + name, label, first.file, first.line)
      }
    }
    var emitted = 0
    var budget = 28 << 20
    // Gyr's path search compares UTF-8 bytes before comparing line numbers.
    for path in marks.keys.sorted(by: { $0.utf8.lexicographicallyPrecedes($1.utf8) }) {
      guard let byLine = marks[path] else { continue }
      for line in byLine.keys.sorted() where emitted < 30000 && budget > 0 {
        if let m = byLine[line] {
          record("g", m.status, m.label, path, line)
          budget -= path.utf8.count + m.label.utf8.count + 36
          emitted += 1
        }
      }
    }
    let suggestions = sorted.filter { !$0.hint.isEmpty && $0.count.hits < $0.count.total }
    for metric in [Metric.edge, .branch, .condition, .toggle, .state] {
      for p in suggestions.lazy.filter({ $0.metric == metric }).prefix(60) {
        record("c", "Test · \(p.module):\(p.line)", p.hint, p.file, p.line)
      }
    }
    for note in notes.prefix(128) { record("c", "Unknown · trace", note) }
    for p in sorted {
      let label = "\(p.metric.rawValue) · \(p.module):\(p.line) · \(p.label)"
      let detail = "\(p.count.status) · \(p.count.label)"
      budget -= label.utf8.count + detail.utf8.count + p.file.utf8.count + 24
      if budget < 0 {
        record("c", "Unknown · display limit", "Narrow the capture to inspect more points")
        break
      }
      record("c", label, detail, p.file, p.line)
    }
    if stale.isEmpty && !truncated && !cancelled && !points.isEmpty && history.last != snapshot {
      guard !baseline.isSymlink else { throw Failure("Linked coverage baseline") }
      if last.count >= 128 && last[key] == nil, let obsolete = last.keys.sorted().first {
        last[obsolete] = nil
      }
      last[key] = Array(history.suffix(2)) + [snapshot]
      try JSONEncoder().encode(last).write(to: baseline, options: .atomic)
    }
  }
}

extension Project {
  func coverage(trace selected: String) throws {
    try prepare()
    let preferred = preferredTestbench()
    let named = output.appendingPathComponent(preferred + ".vcd")
    let capture: URL
    if !selected.isEmpty {
      capture = URL(fileURLWithPath: selected, relativeTo: root).standardizedFileURL
    } else if settings["wave"] == nil && preferred.isIdentifier
      && (exists(named)
        || exists(named.deletingPathExtension().appendingPathExtension("coverage.dat")))
    {
      capture = named
    } else {
      capture = try trace()
    }
    let counters = capture.deletingPathExtension().appendingPathExtension("coverage.dat")
    guard exists(capture) || exists(counters) else {
      throw Failure(
        "Run a simulation before inspecting coverage. Enable coverageEnabled for branch and condition counts."
      )
    }
    let sources = try (files + tests).flatMap(StateSource.modules)
    var report = CoverageReport()
    if exists(counters) {
      try report.counters(
        counters, sources: sources.filter { files.contains($0.file) }, project: self)
    }
    if exists(capture) {
      let wave: WaveRecording
      if capture.pathExtension.lowercased() == "fst" {
        let vcd = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString + ".vcd")
        defer { try? fm.removeItem(at: vcd) }
        _ = try run("fst2vcd", ["-f", capture.path, "-o", vcd.path], cwd: root)
        wave = try readWaveform(vcd)
      } else {
        wave = try readWaveform(capture)
      }
      if wave.limited {
        report.notes.append("Limited waveform preview. Missing transitions are unknown.")
      }
      try report.waveform(wave, sources: sources, project: self)
    }
    if cancelled { throw Failure("Cancelled") }
    try report.publish(self, trace: capture)
  }
}
