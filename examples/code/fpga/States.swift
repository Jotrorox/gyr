import Foundation

// State names and direct branches remain available even while an unfinished
// design does not elaborate. The editor adds observed transitions from the
// selected waveform (including dynamic returns and task-generated edges).
struct StateSource {
  struct Token {
    var text: String
    var line: Int
    let offset: Int
  }
  struct State {
    var name: String
    var value: UInt64
    var line: Int
  }
  struct Machine {
    var signal: String
    var oneHot: Bool
    var states: [State]
    var edges: [Int: [Int: Int]] = [:]
  }
  let file: URL
  let module: String
  let tokens: [Token]
  let endOffset: Int

  // Preserve line numbers while skipping quoted strings and comments.
  static func modules(_ file: URL) throws -> [StateSource] {
    guard (try file.resourceValues(forKeys: [.fileSizeKey])).fileSize ?? 0 <= 8 << 20 else {
      throw Failure("State inspection supports sources up to 8 MiB each")
    }
    return try modules(file, bytes: Array(read(file).utf8))
  }

  // Every token offset must refer to the exact source copy being probed.
  static func modules(_ file: URL, bytes: [UInt8]) throws -> [StateSource] {
    var i = 0
    var line = 1
    var body = [Token]()
    var modules = [StateSource]()
    var inModule = false
    func word(_ c: UInt8) -> Bool {
      c == 95 || c == 36 || c == 39 || (48...57).contains(c) || (65...90).contains(c)
        || (97...122).contains(c)
    }
    func advance() {
      if bytes[i] == 10 { line += 1 }
      i += 1
    }
    while i < bytes.count {
      let a = bytes[i]
      let b = i + 1 < bytes.count ? bytes[i + 1] : 0
      if a <= 32 {
        advance()
        continue
      }
      if a == 47 && b == 47 {
        while i < bytes.count && bytes[i] != 10 { advance() }
        continue
      }
      if a == 47 && b == 42 {
        i += 2
        while i < bytes.count {
          if bytes[i] == 42 && i + 1 < bytes.count && bytes[i + 1] == 47 {
            i += 2
            break
          }
          advance()
        }
        continue
      }
      if a == 34 {
        advance()
        while i < bytes.count {
          let byte = bytes[i]
          advance()
          if byte == 34 { break }
          if byte == 92 && i < bytes.count { advance() }
        }
        continue
      }
      let start = i
      advance()
      if word(a) { while i < bytes.count && word(bytes[i]) { advance() } }
      if a == 60 && b == 61 { advance() }
      let token = String(decoding: bytes[start..<i], as: UTF8.self)
      if token == "module" {
        body.removeAll(keepingCapacity: true)
        inModule = true
      } else if inModule && token == "endmodule" {
        if let name = body.first?.text {
          modules.append(StateSource(file: file, module: name, tokens: body, endOffset: start))
        }
        inModule = false
      } else if inModule {
        guard body.count < 600_000 else {
          throw Failure("State inspection reached 600000 tokens in a module")
        }
        body.append(Token(text: token, line: line, offset: start))
      }
    }
    return modules
  }

  private func text(_ i: Int) -> String { tokens.indices.contains(i) ? tokens[i].text : "" }
  private func close(_ i: Int, _ open: String, _ end: String) -> Int {
    var level = 0
    for j in i..<tokens.count {
      if text(j) == open { level += 1 }
      if text(j) == end {
        level -= 1
        if level == 0 { return j }
      }
    }
    return tokens.count
  }
  func instances(of modules: Set<String>) -> [(String, String)] {
    var result = [(String, String)]()
    for i in tokens.indices where i > 0 && modules.contains(text(i)) {
      var j = i + 1
      if text(j) == "#" && text(j + 1) == "(" { j = close(j + 1, "(", ")") + 1 }
      if text(j + 1) == "(" { result.append((text(j), text(i))) }
    }
    return result
  }

  private func value(_ raw: String) -> UInt64? {
    let literal = raw.replacingOccurrences(of: "_", with: "").lowercased()
    if let mark = literal.firstIndex(of: "'") {
      var right = literal[literal.index(after: mark)...]
      if right.first == "s" { right = right.dropFirst() }
      guard let first = right.first else { return nil }
      if let radix = ["b": 2, "h": 16, "d": 10, "o": 8][String(first)] {
        return UInt64(right.dropFirst(), radix: radix)
      }
      return UInt64(right)
    }
    return UInt64(literal)
  }

  func machines() -> [Machine] {
    var enums = [[State]]()
    var typed = [String: Int]()
    var params = [String: State]()
    var declarations = [String: Int]()
    var cases = [Int]()
    var bitSelectors = [String: [Int]]()
    for i in tokens.indices {
      let token = text(i)
      switch token {
      case "enum":
        var j = i + 1
        while j < min(i + 16, tokens.count) && text(j) != "{" { j += 1 }
        guard text(j) == "{" else { continue }
        var entries = [State]()
        var code: UInt64? = 0
        j += 1
        while j < tokens.count && text(j) != "}" && entries.count < 512 {
          let name = tokens[j]
          j += 1
          if text(j) == "=" {
            code = value(text(j + 1))
            j += 2
          }
          if let v = code, text(j) == "," || text(j) == "}" {
            entries.append(State(name: name.text, value: v, line: name.line))
            code = v == UInt64.max ? nil : v + 1
          } else {
            // Unsupported assignments cannot supply the subsequent implicit index.
            code = nil
            while j < tokens.count && text(j) != "," && text(j) != "}" { j += 1 }
          }
          if text(j) == "," { j += 1 }
        }
        guard text(j) == "}", !entries.isEmpty else { continue }
        if text(i - 1) == "typedef" {
          typed[text(j + 1)] = enums.count
        } else {
          declarations[text(j + 1)] = enums.count
        }
        enums.append(entries)
      case "localparam", "parameter":
        var j = i + 1
        while j < min(tokens.count, i + 512) && text(j) != ";" {
          if text(j) == "=", let v = value(text(j + 1)),
            [",", ";", ")"].contains(text(j + 2))
          {
            let item = tokens[j - 1]
            params[item.text] = State(name: item.text, value: v, line: item.line)
          }
          j += 1
        }
      case "case", "casez", "casex":
        if text(i + 1) == "(" && text(i + 3) == ")" { cases.append(i) }
      case "if":
        if text(i + 1) == "(" && text(i + 3) == "[" && text(i + 5) == "]",
          params[text(i + 4)] != nil
        {
          bitSelectors[text(i + 2), default: []].append(i)
        }
      default:
        if let index = typed[token] { declarations[text(i + 1)] = index }
      }
    }

    // A task can enter another state on behalf of a case arm, e.g.
    // start_spi() dispatches the W5500 controller to ST_SPI_WAIT.
    var task = ""
    var transitions = [String: [String: Set<String>]]()
    for i in tokens.indices {
      if text(i) == "task" { task = text(i + (text(i + 1) == "automatic" ? 2 : 1)) }
      if text(i) == "endtask" { task = "" }
      if !task.isEmpty && text(i) == "<=" {
        let target = text(i + (text(i + 2) == "(" ? 3 : 1))
        transitions[text(i - 1), default: [:]][task, default: []].insert(target)
      }
    }
    var result = [Machine]()
    func add(_ signal: String, oneHot: Bool, arms: [(label: Int, body: Range<Int>)]) {
      guard arms.count >= 2 else { return }
      let labels = Set(arms.map { text($0.label) })
      var values = [State]()
      if !oneHot, let index = declarations[signal] {
        values = enums[index]
      } else if let entries = enums.first(where: {
        $0.filter { labels.contains($0.name) }.count >= 2
      }) {
        values = entries.filter {
          !oneHot || labels.contains($0.name) || !$0.name.hasSuffix("_COUNT")
        }
      } else {
        values = labels.compactMap { params[$0] }.sorted {
          ($0.value, $0.name) < ($1.value, $1.name)
        }
      }
      guard values.count >= 2, values.count <= 256 else { return }
      var byName = [String: Int]()
      for (index, item) in values.enumerated() { byName[item.name] = index }
      guard labels.filter({ byName[$0] != nil }).count >= 2 else { return }
      let existing = result.firstIndex { $0.signal == signal }
      var machine =
        existing.map { result[$0] } ?? Machine(signal: signal, oneHot: oneHot, states: values)
      for (label, body) in arms {
        guard let source = byName[text(label)], source < machine.states.count else { continue }
        machine.states[source].line = tokens[label].line
        for i in body {
          if text(i + 1) == "(", let targets = transitions[signal]?[text(i)] {
            for name in targets {
              if let target = byName[name] {
                machine.edges[source, default: [:]][target] = tokens[i].line
              }
            }
          }
          guard text(i) == "<=" || text(i) == "=" else { continue }
          let lhs = text(i - 1)
          guard lhs == signal || lhs == "next_" + signal || lhs == signal + "_next" else {
            continue
          }
          var j = i + 1
          while j < body.upperBound && j < i + 80 && text(j) != ";" {
            if let target = byName[text(j)], target < machine.states.count,
              j == i + 1 || ["(", "?", ":"].contains(text(j - 1))
            {
              machine.edges[source, default: [:]][target] = tokens[i].line
            }
            j += 1
          }
        }
      }
      if let existing { result[existing] = machine } else { result.append(machine) }
    }
    for i in cases.prefix(512) {
      let oneHot = ["1'b1", "1", "'1"].contains(text(i + 2))
      var signal = oneHot ? "" : text(i + 2)
      var arms = [(label: Int, body: Range<Int>)]()
      var label: Int?
      var depth = 1
      for j in (i + 4)..<tokens.count {
        let token = text(j)
        if token == "case" || token == "casez" || token == "casex" { depth += 1 }
        if token == "endcase" {
          depth -= 1
          if depth == 0 {
            if let label { arms.append((label, label..<j)) }
            break
          }
          continue
        }
        guard depth == 1 else { continue }
        let bit = oneHot && text(j + 1) == "[" && text(j + 3) == "]" && text(j + 4) == ":"
        let plain =
          !oneHot && text(j - 1) != "?" && text(j + 1) == ":"
          && (params[token] != nil || enums.contains { $0.contains { $0.name == token } })
        if bit || plain || token == "default" {
          if let label { arms.append((label, label..<j)) }
          if token == "default" {
            label = nil
            continue
          }
          if bit { signal = token }
          label = bit ? j + 2 : j
        }
      }
      add(signal, oneHot: oneHot, arms: arms)
    }
    for (signal, tests) in bitSelectors.sorted(by: { $0.key < $1.key }) {
      // One-hot phase controllers often use parallel ifs rather than a case.
      let arms = tests.compactMap { i -> (Int, Range<Int>)? in
        let body = close(i + 1, "(", ")") + 1
        if text(body) == "begin" { return (i + 4, body..<close(body, "begin", "end")) }
        guard body < tokens.count else { return nil }
        var end = body
        while end < tokens.count && text(end) != ";" { end += 1 }
        return (i + 4, body..<end)
      }
      add(signal, oneHot: true, arms: arms)
    }
    return result.filter { !$0.edges.isEmpty }.sorted { $0.states.count > $1.states.count }
  }
}

extension StateSource {
  static func locations(_ sources: [StateSource]) -> [String: [String]] {
    let names = Set(sources.map(\.module))
    var locations = [String: [String]]()
    let instances = Dictionary(grouping: sources, by: \.module).mapValues {
      $0.flatMap { $0.instances(of: names) }
    }
    var visited = 0
    func walk(_ module: String, _ path: String, _ depth: Int) {
      guard depth <= 32, visited < 4096 else { return }
      visited += 1
      if locations[module, default: []].count < 64 { locations[module, default: []].append(path) }
      for (instance, child) in instances[module] ?? [] {
        walk(child, path + "." + instance, depth + 1)
      }
    }
    let children = Set(instances.values.flatMap { $0.map { $0.1 } })
    for name in names.subtracting(children).sorted() { walk(name, name, 0) }
    return locations
  }
}

extension Project {
  func states() throws {
    let sources = try (files + tests).flatMap(StateSource.modules)
    let locations = StateSource.locations(sources)
    var count = 0
    for item in sources where files.contains(item.file) {
      if cancelled { throw Failure("Cancelled") }
      for machine in item.machines() {
        guard count < 64 else {
          record("L", "Showing the first 64 state machines")
          return
        }
        count += 1
        let paths = (locations[item.module] ?? []).map { $0 + "." + machine.signal }
        let info = ([machine.oneHot ? "1" : "0"] + paths).joined(separator: "|")
        record("I", item.module + "." + machine.signal, info, item.file.path)
        for state in machine.states {
          record("S", state.name, String(state.value), item.file.path, state.line)
        }
        for source in machine.edges.keys.sorted() {
          for (target, line) in (machine.edges[source] ?? [:]).sorted(by: { $0.key < $1.key }) {
            record("E", String(source), String(target), item.file.path, line)
          }
        }
      }
    }
    record("L", "\(count) state machines · direct branches and captured transitions")
  }
}
