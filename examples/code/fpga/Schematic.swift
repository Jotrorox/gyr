import Foundation

// The two layers use the same local graph. RTL edges are dependencies
// (including guards and address selection); netlist edges are physical pins.
// Keep instances distinct even if slang would normally cache their bodies.
extension Project {
  func schematic(selection: String) throws {
    let cells = selection == "cells"
    var graph = Circuit(root: root)
    if cells {
      let design = try local(".gyr/fpga/design.json")
      guard exists(design) else { throw Failure("Run Synthesize to inspect mapped cells.") }
      let timing = try local(".gyr/fpga/report.json")
      let date = try design.resourceValues(forKeys: [.contentModificationDateKey])
        .contentModificationDate
      let routed = try? timing.resourceValues(forKeys: [.contentModificationDateKey])
        .contentModificationDate
      if let date, let routed, routed >= date, let report = try? json(timing) as? Object {
        graph.readTiming(report)
      }
      guard
        let modules = (try json(design, max: 256 << 20) as? Object)?["modules"]
          as? [String: Object],
        let module = modules[top] ?? modules["top"]
      else {
        throw Failure("The saved netlist does not contain \(top). Rebuild the design.")
      }
      try graph.mapped(module)
      if let date,
        (files + [config]).contains(where: {
          ((try? $0.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate)
            ?? .distantPast) > date
        })
      {
        graph.warning = "Older netlist · rebuild for current RTL"
      }
    } else {
      guard !files.isEmpty else { throw Failure("No RTL sources found") }
      let folder = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
      try fm.createDirectory(at: folder, withIntermediateDirectories: false)
      defer { try? fm.removeItem(at: folder) }
      let ast = folder.appendingPathComponent("ast.json")
      let phase = try configured(for: .synthesis)
      var arguments = [
        "--quiet", "--disable-instance-caching", "--ast-json", ast.path, "--ast-json-source-info",
      ]
      if !top.isEmpty { arguments += ["--top", top] }
      if try !diagnosticOption("strictDrivers", default: !isMinePGA) {
        arguments.append("--allow-dup-initial-drivers")
      }
      if board?.gowin == true
        && !phase.defines.contains(where: { $0 == "SYNTHESIS" || $0.hasPrefix("SYNTHESIS=") })
      {
        arguments.append("-DSYNTHESIS")
      }
      arguments += phase.includes.map { "-I" + $0.path }
      arguments += phase.defines.map { "-D" + $0 }
      arguments += files.map(\.path)
      _ = try run("slang", arguments, cwd: root, seconds: 45)
      guard let design = (try json(ast, max: 128 << 20) as? Object)?["design"] as? Object else {
        throw Failure("Slang did not produce an elaborated design")
      }
      try graph.scope(design, prefix: "")
      try graph.connectRTL()
      graph.preferred = graph.nodes.firstIndex { $0.instance && $0.file == source.path }
    }
    try graph.emit(cells: cells)
  }
}

private struct Circuit {
  enum Role: Int {
    case data, clock, reset, select, port, instance, critical
  }
  struct Connection: Hashable {
    let from: Int
    let to: Int
    let pin: String
    let role: Role
  }
  struct Node {
    let name: String
    var description: String
    var file = ""
    var line = 1
    var clock = ""
    var reset = ""
    var mux = false
    var registered = false
    var instance = false
    var detail: String {
      var text = description
      if registered && !description.hasPrefix("Memory") { text += " · Register" }
      if mux { text += " · Mux/select" }
      if !clock.isEmpty { text += " · Clock " + clock }
      if !reset.isEmpty { text += " · Reset " + reset }
      return text
    }
    var leaf: String { name.split(separator: ".").last.map(String.init) ?? name }
  }
  let root: URL
  var nodes = [Node]()
  var links = Set<Connection>()
  var symbols = [Int: Int]()
  var work = [(node: Object, scope: Int)]()
  var arrivals = [String: Double]()
  var criticalNets = Set<String>()
  var preferred: Int?
  var warning = ""
  var limited = false

  mutating func add(_ node: Node) throws -> Int {
    if cancelled { throw Failure("Stopped") }
    guard nodes.count < 100_000 else { throw Failure("Schematic exceeds 100,000 nodes") }
    nodes.append(node)
    return nodes.count - 1
  }
  mutating func link(_ a: Int, _ b: Int, _ role: Role, _ pin: String = "") {
    if links.count >= 400_000 {
      limited = true
      return
    }
    links.insert(Connection(from: a, to: b, pin: pin, role: role))
  }

  func emit(cells: Bool) throws {
    guard !nodes.isEmpty else { throw Failure("No schematic nodes found") }
    guard !limited else { throw Failure("Schematic exceeds 400,000 connections") }
    // Leave room for compiler output in the editor's 32 MiB command pipe.
    var bytes = 0
    for node in nodes {
      bytes += node.name.utf8.count + node.detail.utf8.count + node.file.utf8.count + 24
    }
    for edge in links { bytes += 28 + edge.pin.utf8.count }
    guard bytes < 26 << 20 else { throw Failure("Schematic report exceeds 26 MiB") }
    let mode = cells ? "Cells" : "RTL"
    record("h", mode)
    for node in nodes {
      record("n", node.name, node.detail, node.file, node.line)
    }
    // Stable order makes repeated navigation and command output reproducible.
    let ordered = links.sorted {
      if $0.from != $1.from { return $0.from < $1.from }
      if $0.to != $1.to { return $0.to < $1.to }
      if $0.role != $1.role { return $0.role.rawValue < $1.role.rawValue }
      return $0.pin < $1.pin
    }
    for e in ordered { record("e", String(e.from), String(e.to), e.pin, e.role.rawValue) }
    var summary = "\(nodes.count) nodes · \(links.count) connections"
    if cells && !arrivals.isEmpty { summary += " · Critical path in amber" }
    if !warning.isEmpty { summary = warning + " · " + summary }
    record("s", mode, summary, "", (preferred ?? 0) + 1)
  }

  func path(_ file: String) -> String {
    guard !file.isEmpty else { return "" }
    let url = URL(fileURLWithPath: file, relativeTo: root).standardizedFileURL
    return url.path.hasPrefix(root.path + "/") ? url.path : ""
  }

  static func isReset(_ name: String) -> Bool {
    let key = name.lowercased()
    if ["sr", "r", "clr", "clear"].contains(key) { return true }
    return key.split(whereSeparator: { $0 == "." || $0 == "_" }).contains {
      $0.hasPrefix("reset") || $0.hasPrefix("rst") || $0 == "arst" || $0 == "srst"
    }
  }
  static func isClock(_ name: String) -> Bool {
    let key = name.lowercased()
    return key == "clock" || key == "clk" || key.hasSuffix("_clk") || key.hasPrefix("clk")
      || key.hasSuffix("_clock") || key == "sclk"
  }
  static func role(_ name: String, other: Role) -> Role {
    if isClock(name) { return .clock }
    if isReset(name) { return .reset }
    return other
  }
  static func symbol(_ ref: Any?) -> Int? {
    guard let str = ref as? String else { return nil }
    return Int(str.prefix(while: { $0 != " " }))
  }

  // First collect declarations in every scope. Later references can cross
  // an instance boundary or refer to a declaration that came later.
  mutating func scope(_ object: Object, prefix: String, owner: Int = -1, depth: Int = 0) throws {
    guard depth < 96 else { throw Failure("Schematic hierarchy exceeds 96 levels") }
    let k = object["kind"] as? String ?? ""
    var scope = prefix
    var parent = owner
    var body = object
    if k == "Instance" {
      guard let instance = object["body"] as? Object, let name = object["name"] as? String else {
        return
      }
      body = instance
      scope = prefix.isEmpty ? name : prefix + "." + name
      var module = Node(name: scope, description: "Module · " + (body["name"] as? String ?? name))
      module.file = path(body["source_file"] as? String ?? "")
      module.line = body["source_line"] as? Int ?? 1
      module.instance = true
      parent = try add(module)
      if owner >= 0 { work.append((object, parent)) }
    } else if k.hasPrefix("Generate") || k == "InstanceArray" {
      if object["isUninstantiated"] as? Bool == true { return }
      let name = object["name"] as? String ?? ""
      if !name.isEmpty {
        scope += "." + name
      } else if let param = (object["members"] as? [Object])?.first,
        param["kind"] as? String == "Parameter",
        let index = param["value"] as? String
      {
        scope += "[\(index)]"
      }
    }
    var ports = [String: String]()
    let members = body["members"] as? [Object] ?? []
    for member in members where member["kind"] as? String == "Port" {
      if let name = member["name"] as? String { ports[name] = member["direction"] as? String }
    }
    for m in members {
      let kind = m["kind"] as? String ?? ""
      if kind == "Instance" || kind.hasPrefix("Generate") || kind == "InstanceArray" {
        try self.scope(m, prefix: scope, owner: parent, depth: depth + 1)
      } else if parent >= 0 && (kind == "Net" || kind == "Variable"),
        let id = m["addr"] as? Int, let name = m["name"] as? String, !name.isEmpty
      {
        let type = m["type"] as? String ?? ""
        let direction = ports[name] ?? ""
        let category = ["In": "Input", "Out": "Output", "InOut": "Inout"][direction]
        var desc = category ?? (type.contains("$[") ? "Memory" : "Signal")
        if Self.isClock(name) { desc += " · Clock" }
        if Self.isReset(name) { desc += " · Reset" }
        let node = Node(
          name: scope + "." + name, description: desc + " · " + type,
          file: path(m["source_file"] as? String ?? ""), line: m["source_line"] as? Int ?? 1)
        let index = try add(node)
        symbols[id] = index
        if category != nil {
          if direction != "Out" { link(index, parent, .instance) }
          if direction != "In" { link(parent, index, .instance) }
        }
        if let initExpr = m["initializer"] as? Object, kind == "Net" {
          work.append((initExpr, index))
        }
      } else if parent >= 0 && ["ContinuousAssign", "ProceduralBlock", "Subroutine"].contains(kind)
      {
        work.append((m, parent))
      }
    }
  }

  // Expressions reference fully elaborated symbol IDs. A subscript on
  // the LHS selects the address but does not itself become a driver.
  func reads(_ value: Any?, depth: Int = 0) -> Set<Int> {
    guard depth < 128 else { return [] }
    if let list = value as? [Object] {
      var refs = Set<Int>()
      for element in list { refs.formUnion(reads(element, depth: depth + 1)) }
      return refs
    }
    guard let obj = value as? Object else { return [] }
    if let addr = Self.symbol(obj["symbol"]), let id = symbols[addr] { return [id] }
    var refs = Set<Int>()
    for (_, child) in obj where child is Object || child is [Object] {
      refs.formUnion(reads(child, depth: depth + 1))
    }
    return refs
  }
  func targets(_ item: Object, depth: Int = 0) -> Set<Int> {
    guard depth < 96 else { return [] }
    if let addr = Self.symbol(item["symbol"]), let id = symbols[addr] { return [id] }
    if let operands = item["operands"] as? [Object] {
      return operands.reduce(into: Set<Int>()) { $0.formUnion(targets($1, depth: depth + 1)) }
    }
    for key in ["value", "operand", "left"] {
      if let val = item[key] as? Object { return targets(val, depth: depth + 1) }
    }
    return []
  }
  mutating func connectRTL() throws {
    for (node, scope) in work {
      if cancelled { throw Failure("Stopped") }
      switch node["kind"] as? String {
      case "Instance":
        for connection in node["connections"] as? [Object] ?? [] {
          guard let port = connection["port"] as? Object, let expr = connection["expr"] as? Object,
            let sym = Self.symbol(port["internalSymbol"]), let child = symbols[sym]
          else { continue }
          let direction = port["direction"] as? String ?? "In"
          if direction != "Out" {
            for outer in reads(expr) { link(outer, child, .port) }
          }
          if direction != "In" {
            for outer in targets(expr) { link(child, outer, .port) }
          }
        }
      case "ContinuousAssign": visit(node["assignment"] as? Object)
      case "ProceduralBlock", "Subroutine":
        let register = node["procedureKind"] as? String == "AlwaysFF"
        visit(node["body"] as? Object, register: register)
      default:
        for from in reads(node) { link(from, scope, .data) }
      }
    }
  }

  mutating func visit(
    _ statement: Object?, guards: Set<Int> = [], clocks: Set<Int> = [], register: Bool = false,
    depth: Int = 0
  ) {
    guard let stmt = statement, depth < 128 else { return }
    let kind = stmt["kind"] as? String ?? ""
    var conditions = guards
    var triggers = clocks
    var clocked = register
    switch kind {
    case "Timed":
      if let timing = stmt["timing"] as? Object {
        let events = timing["events"] as? [Object] ?? [timing]
        for event in events
        where event["edge"] as? String == "PosEdge" || event["edge"] as? String == "NegEdge" {
          triggers.formUnion(reads(event["expr"]))
          clocked = true
        }
      }
    case "Conditional": conditions.formUnion(reads(stmt["conditions"]))
    case "Case": conditions.formUnion(reads(stmt["expr"]))
    case "Assignment":
      guard let lhs = stmt["left"] as? Object else { return }
      let targets = targets(lhs)
      var rhs = stmt["right"] as? Object
      while rhs?["kind"] as? String == "Conversion" { rhs = rhs?["operand"] as? Object }
      let mux = rhs?["kind"] as? String == "ConditionalOp"
      let data = mux ? reads(rhs?["left"]).union(reads(rhs?["right"])) : reads(rhs)
      var selects = reads(lhs).subtracting(targets).union(guards)
      if mux { selects.formUnion(reads(rhs?["conditions"])) }
      for dest in targets {
        let marked = clocked || stmt["isNonBlocking"] as? Bool == true
        if !nodes[dest].registered && !nodes[dest].description.hasPrefix("Memory") {
          nodes[dest].line = stmt["source_line_start"] as? Int ?? nodes[dest].line
          if let file = stmt["source_file_start"] as? String { nodes[dest].file = path(file) }
        }
        if marked { nodes[dest].registered = true }
        if mux || !guards.isEmpty { nodes[dest].mux = true }
        for source in data { link(source, dest, .data) }
        for source in triggers.union(selects) {
          let name = nodes[source].leaf
          let reset = Self.isReset(name)
          let role: Role = reset ? .reset : triggers.contains(source) ? .clock : .select
          if role == .clock { nodes[dest].clock = name }
          if role == .reset { nodes[dest].reset = name }
          link(source, dest, role)
        }
      }
      return
    default: break
    }
    for key in ["body", "stmt", "expr", "ifTrue", "ifFalse", "defaultCase"] {
      if let child = stmt[key] as? Object {
        visit(child, guards: conditions, clocks: triggers, register: clocked, depth: depth + 1)
      }
    }
    for key in ["list", "items"] {
      for child in stmt[key] as? [Object] ?? [] {
        var local = conditions
        if key == "items" { local.formUnion(reads(child["expressions"])) }
        visit(child, guards: local, clocks: triggers, register: clocked, depth: depth + 1)
      }
    }
  }

  mutating func readTiming(_ report: Object) {
    for timing in report["critical_paths"] as? [Object] ?? [] {
      var delay = 0.0
      for hop in timing["path"] as? [Object] ?? [] {
        guard let delta = hop["delay"] as? Double, delta.isFinite else { continue }
        delay += delta
        if let n = hop["net"] as? String { criticalNets.insert(n) }
        if let end = hop["to"] as? Object, let name = end["cell"] as? String {
          arrivals[name] = max(delay, arrivals[name] ?? 0)
        }
      }
    }
  }

  func source(_ object: Object) -> (String, Int) {
    guard let src = (object["attributes"] as? Object)?["src"] as? String else { return ("", 1) }
    for location in src.split(separator: "|") {
      guard let colon = location.lastIndex(of: ":"),
        let line = Int(location[location.index(after: colon)...].prefix(while: { $0.isNumber }))
      else { continue }
      let file = path(String(location[..<colon]))
      if !file.isEmpty { return (file, line) }
    }
    return ("", 1)
  }

  static func category(_ type: String) -> String {
    let kind = type.uppercased()
    if kind.contains("DFF") || kind.contains("LATCH") || kind == "TRELLIS_FF" { return "Register" }
    if kind.contains("RAM") || kind.contains("ROM") || kind.contains("DP16KD")
      || kind.hasPrefix("$MEM")
      || ["SP", "DP", "SDP", "SPX9", "DPX9B", "SDPX9B"].contains(kind)
    {
      return "Memory"
    }
    if kind.contains("MUX") || kind.contains("PFUMX") || kind.contains("L6MUX") { return "Mux" }
    if kind.contains("PLL") || kind.contains("CLK") { return "Clock" }
    if kind.contains("BUF") { return "Buffer" }
    return "Logic"
  }

  // Give each bit a single net node. Collapsing all lanes of a bus into
  // one node would create spurious paths between unrelated drivers.
  mutating func mapped(_ module: Object) throws {
    let cells = module["cells"] as? [String: Object] ?? [:]
    let nets = module["netnames"] as? [String: Object] ?? [:]
    let ports = module["ports"] as? [String: Object] ?? [:]
    var names = [Int: Node]()
    var priority = [Int: Int]()
    for key in Set(nets.keys).union(ports.keys).sorted() {
      guard let item = nets[key] ?? ports[key], let bits = item["bits"] as? [Any] else { continue }
      let (file, line) = source(item)
      let direction = (ports[key]?["direction"] as? String)?.capitalized
      let score =
        direction != nil ? 3 : !file.isEmpty ? 2 : (item["hide_name"] as? Int) == 1 ? 0 : 1
      let off = item["offset"] as? Int ?? 0
      let ascending = item["upto"] as? Int == 1
      guard off > -Int.max / 2 && off < Int.max / 2 else { throw Failure("Invalid net offset") }
      for (i, pin) in bits.enumerated() {
        guard let bit = pin as? Int else { continue }
        let index = off + (ascending ? bits.count - 1 - i : i)
        let full = bits.count > 1 ? "\(key)[\(index)]" : key
        let critical = criticalNets.contains(full) || criticalNets.contains(key)
        let rank = score + (critical ? 4 : 0)
        if let old = priority[bit],
          old > rank || (old == rank && (names[bit]?.name.count ?? 0) <= full.count)
        {
          continue
        }
        var desc = direction ?? "Wire"
        if critical { desc += " · Critical" }
        if Self.isClock(key) { desc += " · Clock" }
        if Self.isReset(key) { desc += " · Reset" }
        priority[bit] = rank
        names[bit] = Node(name: full, description: desc, file: file, line: line)
      }
    }
    var wires = [Int: Int]()
    for bit in names.keys.sorted() {
      if let node = names[bit] { wires[bit] = try add(node) }
    }
    var constants = [String: Int]()
    var maximum = -Double.infinity
    for name in cells.keys.sorted() {
      guard let cell = cells[name], let type = cell["type"] as? String,
        let pins = cell["connections"] as? [String: [Any]],
        let dirs = cell["port_directions"] as? [String: String]
      else { continue }
      let (file, line) = source(cell)
      var label = Self.category(type) + " · " + type
      if let arrival = arrivals[name] {
        label += String(format: " · Critical %.3f ns", arrival)
        if arrival > maximum {
          maximum = arrival
          preferred = nodes.count
        }
      }
      let id = try add(Node(name: name, description: label, file: file, line: line))
      for pin in pins.keys.sorted() {
        guard let bits = pins[pin], let dir = dirs[pin] else { continue }
        for (i, bit) in bits.enumerated() {
          let wire: Int
          if let index = bit as? Int {
            if let found = wires[index] {
              wire = found
            } else {
              wire = try add(Node(name: "$bit[\(index)]", description: "Internal wire"))
              wires[index] = wire
            }
          } else if let value = bit as? String, dir == "input" {
            if let found = constants[value] {
              wire = found
            } else {
              wire = try add(Node(name: "1'b" + value, description: "Constant"))
              constants[value] = wire
            }
          } else {
            continue
          }
          let label = bits.count == 1 ? pin : "\(pin)[\(i)]"
          var role = Self.role(pin, other: .data)
          if role == .clock { nodes[id].clock = nodes[wire].leaf }
          if role == .reset { nodes[id].reset = nodes[wire].leaf }
          if arrivals[name] != nil && criticalNets.contains(nodes[wire].name) { role = .critical }
          if dir != "output" { link(wire, id, role, label) }
          if dir != "input" { link(id, wire, role, label) }
        }
      }
    }
  }
}
