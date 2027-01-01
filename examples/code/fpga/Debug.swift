import Foundation

// Gyr can replay an existing VCD with state and assignment locations. An
// explicit debug run also instruments the selected procedural statements in
// a scratch copy. No debug logic is ever passed to the synthesis flow.
extension StateSource {
  fileprivate var probePrefix: String { "gyr_bp_\(module)_" }

  fileprivate func hasLine(_ line: Int) -> Bool {
    guard let first = tokens.first, let last = tokens.last else { return false }
    return line >= first.line && line <= last.line
  }

  // Ignore comparisons in conditions, for-loop headers and parameter lists.
  // A location is a potential writer. Replay only claims a statement hit if
  // its instrumented probe is also present in the recording.
  fileprivate func assignments() -> [(String, Int)] {
    var parens = 0
    var rows = [(String, Int)]()
    var inDeclaration = false
    for i in tokens.indices {
      switch tokens[i].text {
      case "(": parens += 1
      case ")": parens = max(0, parens - 1)
      case "parameter", "localparam", "typedef": if parens == 0 { inDeclaration = true }
      case ";": inDeclaration = false
      case "=", "<=":
        guard i > 0, parens == 0, !inDeclaration, i + 1 < tokens.count, tokens[i + 1].text != "="
        else { continue }
        var k = i - 1
        while k > 0 && tokens[k].text == "]" {
          var level = 1
          repeat {
            k -= 1
            if tokens[k].text == "]" { level += 1 }
            if tokens[k].text == "[" { level -= 1 }
          } while k > 0 && level > 0
          if k > 0 { k -= 1 }
        }
        let name = tokens[k].text
        if name.isIdentifier && !(k > 0 && tokens[k - 1].text == ".") {
          rows.append((name, tokens[k].line))
        }
      default: break
      }
    }
    return rows
  }

  // Find the statement within a single case arm, if/else or clocked
  // block. Only insert text at lexical token boundaries, preserving source
  // columns before the statement, comments, strings and line numbering.
  private func statement(_ first: Int, _ last: Int) -> Int? {
    func word(_ i: Int) -> String { i <= last ? tokens[i].text : "" }
    var i = first
    func group(_ open: String, _ close: String) -> Bool {
      guard word(i) == open else { return false }
      var depth = 1
      i += 1
      while i < last {
        if word(i) == open { depth += 1 }
        if word(i) == close { depth -= 1 }
        i += 1
        if depth == 0 { return true }
      }
      return false
    }
    if word(i + 1) == ":" { i += 2 }
    if word(i) == "end" && word(i + 1) == "else" { i += 1 }
    if word(i) == "else" { i += 1 }
    if ["always", "always_ff", "always_comb", "always_latch", "initial"].contains(word(i)) {
      i += 1
      if word(i) == "@" {
        i += 1
        if word(i) == "*" { i += 1 } else if !group("(", ")") { return nil }
      }
    }
    if word(i) == "if" {
      i += 1
      guard group("(", ")") else { return nil }
    }
    guard word(i).isIdentifier else { return nil }
    let start = i
    i += 1
    if word(i) == "(" { return group("(", ")") && i == last ? start : nil }
    while word(i) == "[" {
      guard group("[", "]") else { return nil }
    }
    return word(i) == "<=" || word(i) == "=" ? start : nil
  }

  fileprivate func probes(points: [Int], watches: [String]) throws -> [(Int, String)] {
    guard let head = tokens.first(where: { $0.text == ";" }), module.isIdentifier else {
      throw Failure("Cannot locate module header in \(file.lastPathComponent)")
    }
    let names = Set(tokens.map(\.text))
    var dump = watches.filter { names.contains($0) }
    var declarations = ""
    var edits = [(Int, String)]()
    for line in points.sorted() {
      let marker = probePrefix + String(line)
      let event = marker + "_event"
      let location = "\(file.lastPathComponent):\(line)"
      guard !names.contains(marker), !names.contains(event), line > head.line,
        let first = tokens.firstIndex(where: { $0.line == line }),
        let last = tokens.lastIndex(where: { $0.line == line }),
        let owner = tokens[...last].lastIndex(where: {
          [
            "always", "always_ff", "always_comb", "always_latch", "initial", "task", "function",
            "endtask", "endfunction",
          ].contains($0.text)
        }), !["function", "endfunction", "endtask"].contains(tokens[owner].text)
      else {
        throw Failure("Select an executable line in \(location)")
      }
      // Reading a marker inside always @* would put it in the implicit
      // sensitivity list. Trigger an event there and toggle it separately.
      // Clocked blocks can update the probe directly alongside their NBA.
      declarations += " reg \(marker) = 1'b0;"
      let toggle = "\(marker) <= ~\(marker);"
      let hit: String
      if ["always_ff", "initial"].contains(tokens[owner].text) {
        hit = toggle
      } else {
        declarations += " event \(event); always @(\(event)) \(toggle)"
        hit = "-> \(event);"
      }
      if tokens[last].text == "begin", !tokens[first..<last].contains(where: { $0.text == ";" }) {
        edits.append((tokens[last].offset + 5, " " + hit))
      } else if tokens[last].text == ";", !tokens[first..<last].contains(where: { $0.text == ";" }),
        let start = statement(first, last)
      {
        edits.append((tokens[start].offset, "begin \(hit) "))
        edits.append((tokens[last].offset + 1, " end"))
      } else {
        throw Failure("Choose a single procedural write, task call or begin line in \(location)")
      }
      dump.append(marker)
    }
    edits.append((head.offset + 1, declarations))
    // Register the probes after the bench chooses its own dump file at t=0.
    edits.append((endOffset, "initial #0 $dumpvars(0, \(dump.joined(separator: ", "))); "))
    return edits
  }
}

extension Project {
  func debug(trace: String) throws {
    // When a trace is already loaded keep the editor's exact cursor and
    // tracks (which may come from an FST conversion or hardware capture).
    if trace.isEmpty {
      let file = try self.trace()
      if exists(file) && file.pathExtension.lowercased() == "vcd" { try waveform(file) }
    }
    let modules = try (files + tests).flatMap(StateSource.modules)
    let names = Set(modules.map(\.module))
    let hierarchy = Dictionary(grouping: modules, by: \.module).mapValues { list in
      list.flatMap { $0.instances(of: names) }
    }
    let children = Set(hierarchy.values.flatMap { $0.map { $0.1 } })
    var scopes = [String: [String]]()
    var count = 0
    func walk(_ name: String, _ path: String, _ depth: Int) {
      guard depth <= 32, path.utf8.count <= 512, count < 4096 else { return }
      count += 1
      if scopes[name, default: []].count < 64 { scopes[name, default: []].append(path) }
      for (instance, child) in hierarchy[name] ?? [] {
        walk(child, path + "." + instance, depth + 1)
      }
    }
    for top in names.subtracting(children).sorted() { walk(top, top, 0) }
    var budget = 5 << 20
    for item in modules {
      if cancelled { throw Failure("Cancelled") }
      let paths = scopes[item.module] ?? []
      func bindings(_ signal: String) -> String {
        var list = [item.module + "." + signal] + paths.map { $0 + "." + signal }
        if item.module == "mc_play" && signal == "st" { list.append("gyr_play_st") }
        return "|" + list.joined(separator: "|")
      }
      func emit(_ kind: String, _ name: String, _ info: String, _ line: Int) throws {
        budget -= name.utf8.count + info.utf8.count + item.file.path.utf8.count + 24
        guard budget >= 0 else {
          throw Failure("Debug source index exceeds 5 MiB. Narrow sources in fpga.json.")
        }
        record(kind, name, info, item.file.path, line)
      }
      if let first = item.tokens.first, let last = item.tokens.last {
        try emit("b", item.probePrefix, "M\(last.line)", first.line)
      }
      for machine in item.machines() {
        let suffix = bindings(machine.signal)
        for state in machine.states {
          try emit(
            "b", state.name, (machine.oneHot ? "H" : "E") + String(state.value) + suffix, state.line
          )
        }
      }
      for (name, line) in item.assignments() { try emit("d", name, "D" + bindings(name), line) }
    }
  }

  func debugRun(selection: String, breaks: String) throws {
    guard !breaks.isEmpty else { throw Failure("Toggle a breakpoint in the RTL before recording.") }
    var project = self
    project.settings["_debugBreaks"] = breaks
    project.settings["simulator"] = "iverilog"
    project.settings["fastSimulation"] = false
    // A failing assertion can terminate the test after the worker publishes
    // a partial trace. Keep the matching source index available in that case.
    try debug(trace: "loaded")
    try project.testAction(selection.isEmpty ? "simulate" : "run-test", selection: selection)
  }

  func debugSources(in scratch: URL) throws -> [URL] {
    guard let input = settings["_debugBreaks"] as? String else { return files }
    var selected = [URL: Set<Int>]()
    var watches = [String]()
    for row in input.split(separator: "\n") {
      let fields = row.split(separator: "\t", maxSplits: 1)
      guard fields.count == 2, let line = Int(fields[0]), line >= 0 else {
        throw Failure("Invalid breakpoint location")
      }
      let name = String(fields[1])
      if line == 0 {
        if name.isIdentifier && !watches.contains(name) && watches.count < 32 {
          watches.append(name)
        }
        continue
      }
      let path = URL(fileURLWithPath: name, relativeTo: root).standardizedFileURL
        .resolvingSymlinksInPath()
      guard let file = files.first(where: { $0.resolvingSymlinksInPath().path == path.path }) else {
        throw Failure("Probe \(path.lastPathComponent):\(line) must be in a design source")
      }
      selected[file, default: []].insert(line)
    }
    guard (1...16).contains(selected.values.reduce(0, { $0 + $1.count })) else {
      throw Failure("Record requires 1–16 source breakpoints")
    }
    return try files.enumerated().map { index, file in
      guard let lines = selected[file] else { return file }
      var remaining = lines
      let data = Array(read(file).utf8)
      guard data.count <= 8 << 20 else { throw Failure("Debug supports sources up to 8 MiB each") }
      var edits = [(Int, String)]()
      for item in try StateSource.modules(file, bytes: data) {
        let points = remaining.filter { item.hasLine($0) }
        if points.isEmpty { continue }
        edits += try item.probes(points: Array(points), watches: watches)
        remaining.subtract(points)
      }
      if !remaining.isEmpty {
        throw Failure("Choose executable lines in \(file.lastPathComponent)")
      }
      let path = file.path.replacingOccurrences(of: "\\", with: "\\\\")
        .replacingOccurrences(of: "\"", with: "\\\"")
      let copy = scratch.appendingPathComponent("gyr-debug-\(index).sv")
      var result = Data("\u{60}line 1 \"\(path)\" 0\n".utf8)
      var current = 0
      for (offset, insertion) in edits.sorted(by: { $0.0 < $1.0 }) {
        result.append(contentsOf: data[current..<offset])
        result.append(contentsOf: insertion.utf8)
        current = offset
      }
      result.append(contentsOf: data[current...])
      try result.write(to: copy, options: .atomic)
      return copy
    }
  }
}
