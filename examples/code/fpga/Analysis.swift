import Foundation

struct Issue {
  let path: String
  let line: Int
  let column: Int
  let message: String
  var severity = 1
  var initialDriver: String? = nil
}
struct Symbol {
  let name: String
  let info: String
  let file: String
  let line: Int
  let column: Int
  var scope = ""
  var kind = "Variable"
  var value = ""
  var type = ""
  var direction = ""
  var bits: [String] {
    if let m = matches(#"\[(-?\d+):(-?\d+)\]"#, type).first, let a = Int(m[1]), let b = Int(m[2]),
      abs(Double(a) - Double(b)) < 4096
    {
      return (min(a, b)...max(a, b)).map { "\(name)[\($0)]" }
    }
    return [name]
  }
}
struct Design {
  var issues: [Issue] = []
  var symbols: [Symbol] = []
  var hierarchy: [(String, String, String, Int)] = []
  var pins: [String] = []
  var assignments: [String: String] = [:]
  var physical: Set<String> = []
  var paths: [String: String] = [:]
  var bindings = Bindings()

  func original(_ file: String, _ root: URL) -> String {
    let path = URL(fileURLWithPath: file, relativeTo: root).standardizedFileURL.path
    return paths[path] ?? path
  }

  mutating func walk(_ node: Object, root: URL, scope: String = "", depth: Int = 0) {
    guard depth < 128, symbols.count < 60000, let kind = node["kind"] as? String else { return }
    let name = node["name"] as? String ?? ""
    let file = original(node["source_file"] as? String ?? "", root)
    let line = node["source_line"] as? Int ?? 1
    let col = node["source_column"] as? Int ?? 1
    if kind == "Instance", let body = node["body"] as? Object {
      let module = body["name"] as? String ?? name
      let members = body["members"] as? [Object] ?? []
      let params = members.filter { $0["kind"] as? String == "Parameter" }.map {
        "\($0["name"] ?? "")=\($0["value"] ?? "")"
      }
      let ports = (node["connections"] as? [Object] ?? []).compactMap { c -> String? in
        guard let port = c["port"] as? Object, let id = port["name"] as? String else { return nil }
        let expr = c["expr"] as? Object ?? [:]
        let val = expr["left"] as? Object ?? expr
        let s =
          (val["symbol"] as? String)?.split(separator: " ").last.map(String.init) ?? val["constant"]
          as? String ?? val["kind"] as? String ?? "open"
        return ".\(id)(\(s))"
      }
      let full = scope.isEmpty ? name : scope + "." + name
      if !scope.isEmpty {
        bindings.instances[Site(file: file, line: line, column: col)] = full
      }
      hierarchy.append((full, ([module] + params + ports).joined(separator: "  "), file, line))
      symbols.append(
        Symbol(
          name: module, info: "module " + module,
          file: original(body["source_file"] as? String ?? file, root),
          line: body["source_line"] as? Int ?? line, column: body["source_column"] as? Int ?? col,
          scope: full, kind: "Module"))
      for member in members { walk(member, root: root, scope: full, depth: depth + 1) }
      return
    }
    if ["Port", "Variable", "Net", "Parameter", "Subroutine"].contains(kind), !name.isEmpty {
      let type = node["type"] as? String ?? ""
      let dir = node["direction"] as? String ?? ""
      let val = node["value"] as? String ?? ""
      let dirName = ["In": "input", "Out": "output", "InOut": "inout"][dir] ?? dir
      var symbol = Symbol(
        name: name, info: "", file: file, line: line, column: col, scope: scope, kind: kind,
        value: val, type: type, direction: dir)
      let sign = type.contains("signed") && !type.contains("unsigned") ? "signed" : "unsigned"
      let info = [
        dirName.isEmpty ? kind.lowercased() : dirName, type, name, val.isEmpty ? "" : "= " + val,
        "· \(symbol.bits.count) bit \(sign)", "· " + scope,
      ].filter { !$0.isEmpty }.joined(separator: " ")
      symbol = Symbol(
        name: name, info: info, file: file, line: line, column: col, scope: scope, kind: kind,
        value: val, type: type, direction: dir)
      symbols.append(symbol)
      if let addr = node["addr"] as? Int { bindings.declarations[addr] = symbol.site }
      if kind == "Port" && !scope.contains(".") { pins += symbol.bits }
    }
    for item in node["members"] as? [Object] ?? [] {
      walk(
        item, root: root,
        scope: kind.hasPrefix("Generate") && !name.isEmpty ? scope + "." + name : scope,
        depth: depth + 1)
    }
  }

  mutating func validate(_ project: Project, _ overlays: [String: String]) {
    guard let url = project.constraint else { return }
    let text = overlays[url.path] ?? read(url)
    if let board = project.board { physical = board.pins() }
    var used = Set<String>()
    let known = Set(pins)
    // MinePGA reserves both bridge pins but only transmits. Keep the RX
    // reservation in the duplicate-pin check even while it has no RTL.
    let reservations = Set(
      project.settings["reservedPorts"] as? [String] ?? (project.isMinePGA ? ["RXD"] : []))
    var unknown = Set<String>()
    for (i, line) in text.components(separatedBy: "\n").enumerated() {
      let uncommented = line.range(of: "//").map { line[..<$0.lowerBound] } ?? line[...]
      let src = String(uncommented.prefix(while: { $0 != "#" })).trimmingCharacters(
        in: .whitespaces)
      let pair = pinPair(src)
      func issue(_ msg: String) -> Issue {
        Issue(path: url.path, line: i + 1, column: 1, message: msg)
      }
      func checkPort(_ signal: String) -> Issue? {
        guard !known.isEmpty, !known.contains(signal), unknown.insert(signal).inserted else {
          return nil
        }
        if reservations.contains(signal) {
          var warning = issue("Reserved port \(signal) is unused by \(project.top)")
          warning.severity = 2
          return warning
        }
        return issue("Unknown top-level port \(signal)")
      }
      if src.hasPrefix("IO_PORT") || src.hasPrefix("IO_LOC") {
        guard src.hasSuffix(";") else {
          issues.append(issue("Expected ';' after CST declaration"))
          continue
        }
        if src.hasPrefix("IO_PORT") {
          let properties = matches(#"^IO_PORT\s+"([^"]+)"(?:\s+\w+\s*=\s*[^\s;=]+)+\s*;$"#, src)
          if let attr = properties.first {
            if let problem = checkPort(attr[1]) { issues.append(problem) }
          } else {
            issues.append(issue("Malformed CST port properties"))
          }
          continue
        }
      }
      guard let (signal, pin) = pair else {
        if src.hasPrefix("set_io ") || src.hasPrefix("LOCATE ") || src.hasPrefix("IO_LOC")
          || src.hasPrefix("set_property PACKAGE_PIN ")
        {
          issues.append(issue("Malformed pin assignment"))
        }
        continue
      }
      if let problem = checkPort(signal) { issues.append(problem) }
      if !physical.isEmpty && !physical.contains(pin) {
        issues.append(issue("Pin \(pin) unavailable on \(project.board?.package ?? "package")"))
      }
      if !used.insert(pin).inserted { issues.append(issue("Pin \(pin) is assigned twice")) }
      if assignments.updateValue(pin, forKey: signal) != nil {
        issues.append(issue("Port \(signal) is assigned twice"))
      }
    }
  }

  func template(for file: String, line: Int, test: Bool) throws -> String {
    let mods = symbols.filter { $0.kind == "Module" && $0.file == file && $0.line <= line }
    guard
      let m = mods.max(by: { $0.line < $1.line })
        ?? symbols.first(where: { $0.kind == "Module" && $0.file == file })
    else {
      throw Failure("Place the caret in a module in the elaborated design")
    }
    let members = symbols.filter { $0.scope == m.scope && $0.name.isIdentifier }
    let ports = members.filter { $0.kind == "Port" }
    let params = members.filter { $0.kind == "Parameter" && !$0.value.isEmpty }
    let parameterList =
      params.isEmpty
      ? ""
      : " #(\n    " + params.map { ".\($0.name)(\($0.value))" }.joined(separator: ",\n    ")
        + "\n  )"
    let connections = ports.map { ".\($0.name)(\($0.name))" }.joined(separator: ",\n    ")
    let instance = "\(m.name)\(parameterList) dut (\n    \(connections)\n  );\n"
    if !test { return instance }
    var s = "\u{60}timescale 1ns/1ps\nmodule \(m.name)_tb;\n"
    for p in ports {
      let range = matches(#"\[[^\]]+\]"#, p.type).map { $0[0] }.joined()
      s +=
        "  logic \(range.isEmpty ? "" : range + " ")\(p.name)\(p.direction == "In" ? " = '0" : "");\n"
    }
    s += "\n  " + instance
    if let clock = ports.first(where: {
      $0.direction == "In" && ["clk", "clock", "i_clk"].contains($0.name.lowercased())
    }) {
      s += "  always #5 \(clock.name) = ~\(clock.name);\n"
    }
    return s
      + "\n  initial begin\n    $dumpfile(\"wave.vcd\");\n    $dumpvars(0, \(m.name)_tb);\n    // Add stimulus and assertions here.\n    #1000 $finish;\n  end\nendmodule\n"
  }
}

func pinPair(_ line: String) -> (String, String)? {
  for pat in [
    #"^set_io\s+(?:-\w+\s+)*"?([^"\s]+)"?\s+(\w+)"#,
    #"(?i)^LOCATE\s+COMP\s+"([^"]+)"\s+SITE\s+"?(\w+)"#,
    #"^IO_LOC\s+"([^"]+)"\s+(\w+)\s*;\s*(?://.*)?$"#,
    #"^IO_LOC\s+"([^"]+)"\s+"(\w+)"\s*;\s*(?://.*)?$"#,
  ] {
    if let m = matches(pat, line).first { return (m[1], m[2]) }
  }
  if let m = matches(
    #"^set_property\s+PACKAGE_PIN\s+(\w+)\s+\[get_ports\s+\{?([^\s}]+?)\}?\]"#, line
  ).first {
    return (m[2], m[1])
  }
  return nil
}

extension Project {
  func analyze(
    overlays: [String: String] = [:], simulation: Bool = false, lint: Bool = false,
    navigation: Bool = false
  )
    throws -> Design
  {
    var result = Design()
    let scratch = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    try fm.createDirectory(at: scratch, withIntermediateDirectories: false)
    defer { try? fm.removeItem(at: scratch) }
    let phase = try configured(for: simulation ? .simulation : .synthesis)
    let entry = simulation ? preferredTestbench(overlays: overlays) : top
    // MinePGA's seven testbenches are independent. Compiling all seven
    // on every keystroke also reports lint from unrelated test cases.
    let benches =
      isMinePGA ? tests.filter { $0.deletingPathExtension().lastPathComponent == entry } : tests
    let units = files + (simulation ? benches : [])
    guard !units.isEmpty else { throw Failure("No RTL sources found. Check fpga.json.") }
    var sourcePaths = [String]()
    var folders = [String]()
    for (path, text) in overlays where path.hasPrefix(root.path + "/") {
      let file = URL(fileURLWithPath: path)
      guard (hdl + headers).contains(file.pathExtension.lowercased()),
        file.standardizedFileURL.path.hasPrefix(root.path + "/")
      else { continue }
      let dest = scratch.appendingPathComponent(relative(file))
      try fm.createDirectory(
        at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
      try text.write(to: dest, atomically: true, encoding: .utf8)
      result.paths[dest.path] = path
      if headers.contains(file.pathExtension.lowercased()) {
        folders.append(dest.deletingLastPathComponent().path)
      }
    }
    for file in units {
      let shadow = scratch.appendingPathComponent(relative(file))
      sourcePaths.append(exists(shadow) ? shadow.path : file.path)
      if exists(shadow) { folders.append(file.deletingLastPathComponent().path) }
    }
    func arguments(_ project: Project) -> [String] {
      var macros = project.defines
      // Match the Gowin read_verilog flow's built-in definition.
      if !simulation && project.board?.gowin == true
        && !macros.contains(where: { $0 == "SYNTHESIS" || $0.hasPrefix("SYNTHESIS=") })
      {
        macros.append("SYNTHESIS")
      }
      return (folders + project.includes.map(\.path)).map { "-I" + $0 } + macros.map { "-D" + $0 }
    }
    let ast = scratch.appendingPathComponent("ast.json")
    let diag = scratch.appendingPathComponent("issues.json")
    let strict = try diagnosticOption("strictDrivers", default: !isMinePGA)
    let opts = ["--quiet", "--diag-column-unit", "byte", "--diag-json", diag.path]
    let sources = (entry.isEmpty ? [] : ["--top", entry]) + arguments(phase) + sourcePaths
    let driverFlags = strict ? [] : ["--allow-dup-initial-drivers"]
    let status = try run(
      "slang", opts + ["--ast-json", ast.path, "--ast-json-source-info"] + driverFlags + sources,
      cwd: root,
      quiet: true, seconds: 15)
    guard exists(diag) else {
      throw Failure(
        "Slang did not produce diagnostics. Check the installed version and project settings.")
    }
    try result.readSlangIssues(diag, project: self)
    if status != 0 && !result.issues.contains(where: { $0.severity == 1 }) {
      throw Failure("slang failed. Check project paths, module names and defines.")
    }
    // The primary pass above still rejects multiple clocked writers.
    // Recheck with the stricter initial-block rule to surface portability
    // warnings without treating every driver conflict as a warning.
    if !strict && status == 0 {
      let compatibility = try run(
        "slang", opts + ["-Wno-error=multiple-always-assigns"] + sources,
        cwd: root, quiet: true, seconds: 15)
      guard compatibility == 0 else { throw Failure("Slang initial-driver check failed") }
      try result.readSlangIssues(diag, project: self, initialDriversOnly: true)
    }
    if let tree = try? json(ast) as? Object, let design = tree["design"] as? Object {
      result.walk(design, root: root)
      if navigation {
        result.bindings.collect(design, root: root, paths: result.paths)
        result.bindings.declarations.removeAll()
      }
    }
    if !simulation { result.validate(self, overlays) }
    let lintEnabled = try diagnosticOption("lintEnabled", default: true)
    if lint && status == 0 && lintEnabled {
      let lintArgs = arguments(try phase.configured(for: .lint))
      let sarif = scratch.appendingPathComponent("lint.sarif")
      let flags = [
        "--lint-only", "--timing", "-Wno-fatal", "--Mdir", scratch.path,
        "--diagnostics-sarif-output", sarif.path,
      ]
      let rc = try run(
        "verilator",
        flags + (entry.isEmpty ? [] : ["--top-module", entry]) + lintArgs + sourcePaths,
        cwd: root, quiet: true, seconds: 25)
      let report = try? json(sarif) as? Object
      let run = (report?["runs"] as? [Object])?.first
      let before = result.issues.count
      var driverWarnings = [Site: String]()
      for issue in result.issues {
        if let signal = issue.initialDriver {
          driverWarnings[Site(file: issue.path, line: issue.line, column: issue.column)] = signal
        }
      }
      for item in run?["results"] as? [Object] ?? [] {
        guard let place = (item["locations"] as? [Object])?.first?["physicalLocation"] as? Object,
          let uri = (place["artifactLocation"] as? Object)?["uri"] as? String,
          let path = URL(string: uri)?.path,
          let region = place["region"] as? Object,
          let msg = (item["message"] as? Object)?["text"] as? String
        else { continue }
        let site = Site(
          file: result.original(path, root), line: region["startLine"] as? Int ?? 1,
          column: region["startColumn"] as? Int ?? 1)
        let rule = item["ruleId"] as? String ?? "lint"
        let severity = item["level"] as? String == "error" ? 1 : 2
        let summary = String(msg.prefix(while: { $0 != "\n" }))
        // The Slang issue includes the second writer's source location.
        // Suppress only the duplicate warning on the very same signal.
        if rule == "MULTIDRIVEN", severity == 2, let signal = driverWarnings[site],
          summary.contains("'\(signal)'")
        {
          continue
        }
        result.issues.append(
          Issue(
            path: site.file, line: site.line, column: site.column,
            message: "Verilator [\(rule)] · " + summary, severity: severity))
      }
      if rc != 0 && !result.issues.dropFirst(before).contains(where: { $0.severity == 1 }) {
        throw Failure("Verilator failed without a location. Check SARIF support.")
      }
    }
    return result
  }
}
