import Foundation

private let profileKinds = ["LUT", "FF", "ALU", "BRAM", "DSP"]
private let limits = ["maxFanout", "maxDepth", "minMHz", "maxDropMHz", "minPackingPercent"]

extension Project {
  func profileBudgets() throws -> [String: Double] {
    guard let raw = settings["profileBudgets"] else { return [:] }
    guard let entries = raw as? Object else {
      throw Failure("Expected an object for profileBudgets")
    }
    var result = [String: Double]()
    for (name, value) in entries {
      guard profileKinds.contains(name) || limits.contains(name), let n = value as? NSNumber,
        CFGetTypeID(n) != CFBooleanGetTypeID(), n.doubleValue.isFinite, n.doubleValue >= 0,
        name != "minPackingPercent" || n.doubleValue <= 100
      else { throw Failure("Invalid profileBudgets entry \(name)") }
      result[name] = n.doubleValue
    }
    return result
  }
}

private func profileDate(_ url: URL) -> Double {
  (try? url.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate)?
    .timeIntervalSince1970 ?? 0
}

private func memoryID(_ cell: String) -> String {
  var key = cell[...]
  if key.hasSuffix("_AUX") { key = key.dropLast(4) }
  while let i = key.lastIndex(of: "."), Int(key[key.index(after: i)...]) != nil {
    key = key[..<i]
  }
  return String(key)
}

private func metric(_ type: String) -> String? {
  switch type {
  case "ICESTORM_RAM": return "BRAM"
  case "ICESTORM_DSP": return "DSP"
  case "TRELLIS_COMB": return "LUT"
  default:
    let label = BuildDashboard.resource(type)
    return label == "Flip-flops" ? "FF" : label
  }
}

private struct ProfileReading: Codable {
  let date: Double
  let routed: Bool
  let seed: Int?
  let used: [String: Int]
  let clocks: [String: Double]
}

// Capture the results before the seed's temporary routed netlist is removed.
// Instance ownership is inferred from surviving hierarchy prefixes. One wide
// primitive can expand to several physical memory sites during packing.
struct ProfileSnapshot: Codable {
  struct Instance: Codable {
    let module: String
    let file: String
    let line: Int
  }

  struct Memory: Codable {
    let width: Int
    let words: Int
    let source: String
  }

  let board: String
  let top: String
  let date: Double
  var routed = false
  var instances = [String: Instance]()
  var placed = [String: [String: Int]]()
  var memorySites = [String: Int]()
  var declarations = [String: Memory]()
  fileprivate var history = [ProfileReading]()

  init(project: Project) {
    board = project.board?.name ?? ""
    top = project.top
    date = profileDate(project.output.appendingPathComponent("design.json"))
  }

  init(project: Project, design: Design, declarations file: URL) {
    self.init(project: project)
    if let previous = try? Self.load(project), previous.top == top && previous.board == board {
      history = previous.history
    }
    for (name, detail, path, line) in design.hierarchy where name.hasPrefix(top + ".") {
      let key = String(name.dropFirst(top.count + 1))
      let module = String(detail.prefix { $0 != " " })
      instances[key] = Instance(
        module: module, file: project.relative(URL(fileURLWithPath: path)), line: line)
    }
    guard let size = try? file.resourceValues(forKeys: [.fileSizeKey]).fileSize,
      size <= 16 << 20
    else { return }
    // Yosys can spell an identifier either directly or as a $pub@ index
    // followed by a comment containing its unescaped name.
    var module = top
    var source = ""
    for line in read(file).split(separator: "\n") {
      let words = line.split(whereSeparator: \.isWhitespace)
      guard let first = words.first, let id = words.last else { continue }
      if first == "attribute", words.count >= 3, words[1] == #"\src"# {
        source = line.split(separator: "\"").dropFirst().first.map(String.init) ?? ""
      } else if first == "module" {
        module = String(id.drop(while: { $0 == "\\" }))
        source = ""
      } else if first == "memory", words.count >= 6, words[1] == "width", words[3] == "size",
        let width = Int(words[2]), let count = Int(words[4]), width > 0, count > 0
      {
        let name = String(id.drop(while: { $0 == "\\" }))
        declarations[module + "." + name] = Memory(width: width, words: count, source: source)
        source = ""
      }
    }
    // The Gowin front end dumps unspecialized declarations. Prefer Slang's
    // elaborated widths when an individual instance overrides a parameter.
    for symbol in design.symbols where symbol.kind == "Variable" && symbol.type.contains("$[") {
      guard
        let match = matches(
          #"^(?:logic|bit|reg)(?: signed)?\[(-?\d+):(-?\d+)\]\$\[(-?\d+):(-?\d+)\]$"#, symbol.type
        ).first
      else { continue }
      let n = match.dropFirst().compactMap { Int32($0).map(Int.init) }
      guard n.count == 4 else { continue }
      let key = symbol.scope + "." + symbol.name
      let location = project.relative(URL(fileURLWithPath: symbol.file)) + ":\(symbol.line)"
      declarations[key] = Memory(
        width: abs(n[0] - n[1]) + 1,
        words: abs(n[2] - n[3]) + 1, source: location)
    }
  }

  static func load(_ project: Project) throws -> Self {
    let file = try project.local(".gyr/fpga/profile.json")
    guard let size = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize, size <= 16 << 20
    else { throw Failure("Profile metadata exceeds 16 MiB") }
    let profile = try JSONDecoder().decode(Self.self, from: Data(contentsOf: file))
    // Cached project files can be edited. Bound each count before summing
    // resource totals across instances.
    guard
      profile.placed.values.allSatisfy({ row in
        row.values.allSatisfy { (0...250_000).contains($0) }
      })
    else { throw Failure("Invalid physical resource count in profile metadata") }
    return profile
  }

  func owner(_ name: String) -> String {
    var key = name[...]
    while let i = key.lastIndex(of: ".") {
      key = key[..<i]
      let candidate = String(key)
      if instances[candidate] != nil { return candidate }
    }
    return top
  }

  func memory(_ name: String) -> Memory? {
    if let exact = declarations[top + "." + name] { return exact }
    let instance = owner(name)
    guard let module = instances[instance]?.module else { return nil }
    return declarations[module + "." + name.dropFirst(instance.count + 1)]
  }

  mutating func place(_ name: String, type: String, cell: Object) {
    let key = owner(name)
    if type == "ICESTORM_LC" {
      // The physical LC combines LUT, optional carry and optional register.
      placed[key, default: [:]]["LC", default: 0] += 1
      let params = cell["parameters"] as? Object
      if let enable = params?["DFF_ENABLE"] as? String, enable.hasSuffix("1") {
        placed[key, default: [:]]["FF", default: 0] += 1
      }
      return
    }
    guard let kind = metric(type) else { return }
    placed[key, default: [:]][kind, default: 0] += 1
    if kind == "BRAM" {
      let raw = type == "ICESTORM_RAM" && name.hasSuffix("_RAM") ? String(name.dropLast(4)) : name
      memorySites[memoryID(raw), default: 0] += 1
    }
  }

  func save(project: Project) throws {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    try encoder.encode(self).write(
      to: project.output.appendingPathComponent("profile.json"), options: .atomic)
  }

  fileprivate var totals: [String: Int] {
    var result = [String: Int]()
    for counters in placed.values {
      for (label, count) in counters { result[label, default: 0] += count }
    }
    return result
  }

  mutating func finish(project: Project, summary: Object) throws {
    var used = totals
    for kind in profileKinds where !routed || (kind == "LUT" && used["LC"] != nil) {
      used[kind] = summary[kind == "FF" ? "Flip-flops" : kind] as? Int ?? 0
    }
    var clocks = [String: Double]()
    for (key, value) in summary where key.hasPrefix("frequency:") {
      clocks[String(key.dropFirst(10))] = value as? Double
    }
    history.append(
      ProfileReading(
        date: date, routed: routed, seed: summary["seed"] as? Int,
        used: used, clocks: clocks))
    history = Array(history.suffix(16))
    try save(project: project)
    if project.settings["profileBudgets"] != nil {
      try project.profile(warningsOnly: true)
    }
  }
}

private struct ProfileSite: Hashable, Comparable {
  let file: String
  let line: Int

  static func < (lhs: Self, rhs: Self) -> Bool { (lhs.file, lhs.line) < (rhs.file, rhs.line) }

  // Cell sources can include both an RTL expression and the technology
  // library mapping. Ignore the latter and preserve only project locations.
  static func parse(_ raw: Any?, root: URL) -> Self? {
    guard let text = raw as? String else { return nil }
    for source in text.split(separator: "|") {
      guard let colon = source.lastIndex(of: ":"),
        let line = Int(source[source.index(after: colon)...].prefix(while: \.isNumber)),
        line > 0 && line <= Int(UInt32.max)
      else { continue }
      let file = String(source[..<colon])
      if file.hasPrefix("/") && !file.hasPrefix(root.path + "/") { continue }
      let url = URL(fileURLWithPath: file, relativeTo: root).standardizedFileURL
      if url.path.hasPrefix(root.path + "/") { return Self(file: url.path, line: line) }
    }
    return nil
  }
}

private struct ProfileGraph {
  struct Node {
    let name: String
    let type: String
    let combinational: Bool
    var source: ProfileSite?
    var inputs = [Int]()
    var outputs = [Int]()
    var depth = 0
    var loads = 0
    var signal = ""
  }

  var nodes = [Node]()
  var synthesis = [String: [String: Int]]()
  var memories = [String: Int]()
  var unresolved = 0

  init(module: Object, project: Project, snapshot: inout ProfileSnapshot) throws {
    guard let cells = module["cells"] as? [String: Object], cells.count <= 250_000
    else { throw Failure("Expected a mapped netlist with at most 250,000 cells") }
    for (name, cell) in cells where cell["type"] as? String == "$scopeinfo" {
      guard snapshot.instances[name] == nil, let attrs = cell["attributes"] as? Object,
        let mod = attrs["module_hdlname"] as? String,
        let site = ProfileSite.parse(attrs["cell_src"], root: project.root)
      else { continue }
      snapshot.instances[name] = .init(
        module: mod,
        file: project.relative(URL(fileURLWithPath: site.file)), line: site.line)
    }

    var aliases = [Int: (name: String, site: ProfileSite?)]()
    for (name, net) in module["netnames"] as? [String: Object] ?? [:] {
      guard let bits = net["bits"] as? [Any], net["hide_name"] as? Int != 1 else { continue }
      let site = ProfileSite.parse((net["attributes"] as? Object)?["src"], root: project.root)
      // Yosys lists bits least significant first, including ascending ranges.
      let offset = Int(net["offset"] as? Int32 ?? 0)
      let ascending = net["upto"] as? Int == 1
      for (i, bit) in bits.enumerated() {
        guard let id = bit as? Int else { continue }
        let index = offset + (ascending ? bits.count - 1 - i : i)
        let label = bits.count > 1 || offset != 0 ? "\(name)[\(index)]" : name
        if let old = aliases[id] {
          if old.site != nil && site == nil { continue }
          if (old.site == nil) == (site == nil)
            && (old.name.count, old.name) <= (label.count, label)
          {
            continue
          }
        }
        aliases[id] = (label, site)
      }
    }

    var drivers = [Int: Int]()
    var loads = [Int: Int]()
    var terminals = 0
    for (name, cell) in cells {
      if cancelled { throw Failure("Stopped") }
      guard let type = cell["type"] as? String, type != "$scopeinfo" else { continue }
      let kind = metric(type)
      if let kind {
        synthesis[snapshot.owner(name), default: [:]][kind, default: 0] += 1
        if kind == "BRAM" { memories[memoryID(name), default: 0] += 1 }
      }
      // Count technology logic stages. Memories, registers, I/O and unknown
      // primitives form boundaries, so paths never cross a storage element.
      let logic =
        kind == "LUT" || kind == "ALU" || type.hasPrefix("MUX")
        || type == "SB_CARRY" || type == "CCU2C" || type == "PFUMX" || type == "L6MUX21"
      let source = ProfileSite.parse((cell["attributes"] as? Object)?["src"], root: project.root)
      var node = Node(name: name, type: type, combinational: logic, source: source)
      let directions = cell["port_directions"] as? [String: String] ?? [:]
      for (port, bits) in cell["connections"] as? [String: [Any]] ?? [:] {
        terminals += bits.count
        guard terminals <= 5_000_000 else { throw Failure("Profiler limit of 5,000,000 terminals") }
        for case let bit as Int in bits {
          if directions[port] == "output" {
            node.outputs.append(bit)
            drivers[bit] = nodes.count
          } else if directions[port] == "input" || directions[port] == "inout" {
            node.inputs.append(bit)
            loads[bit, default: 0] += 1
          }
        }
      }
      nodes.append(node)
    }
    // Kahn's algorithm bounds work even for feedback loops. Multiple pins
    // driven by one bit are distinct loads and each contributes one edge.
    var followers = [[Int]](repeating: [], count: nodes.count)
    var indegree = [Int](repeating: 0, count: nodes.count)
    var ready = [Int]()
    for index in nodes.indices {
      let node = nodes[index]
      if let bit = node.outputs.max(by: {
        (loads[$0, default: 0], $0) < (loads[$1, default: 0], $1)
      }) {
        nodes[index].loads = loads[bit] ?? 0
        nodes[index].signal = aliases[bit]?.name ?? node.name
        if node.source == nil { nodes[index].source = aliases[bit]?.site }
      } else {
        nodes[index].signal = node.name
      }
      guard node.combinational else { continue }
      for bit in node.inputs {
        guard let src = drivers[bit], nodes[src].combinational else { continue }
        followers[src].append(index)
        indegree[index] += 1
      }
      if indegree[index] == 0 {
        ready.append(index)
        nodes[index].depth = 1
      }
    }
    var cursor = 0
    while cursor < ready.count {
      let i = ready[cursor]
      cursor += 1
      for j in followers[i] {
        nodes[j].depth = max(nodes[j].depth, nodes[i].depth + 1)
        indegree[j] -= 1
        if indegree[j] == 0 { ready.append(j) }
      }
    }
    for i in nodes.indices where indegree[i] > 0 {
      nodes[i].depth = 0
      unresolved += 1
    }
  }
}

private struct ProfileHeat {
  var levels = 0
  var fanout = 0
  var arrival = 0.0
  var path = 0.0

  var label: String {
    var values = [String]()
    if arrival > 0 { values.append(String(format: "%.3f ns", arrival)) }
    if levels > 0 { values.append("\(levels) levels") }
    if fanout > 0 { values.append("\(fanout) loads") }
    return values.joined(separator: " · ")
  }
}

private func usage(_ data: [String: Int]) -> String {
  (profileKinds + ["LC"]).compactMap { key in
    guard let count = data[key], count > 0 else { return nil }
    return "\(count) \(key)"
  }.joined(separator: " · ")
}

private struct ProfileReport {
  let project: Project
  let snapshot: ProfileSnapshot
  let graph: ProfileGraph
  let report: Object
  let budgets: [String: Double]
  let warningsOnly: Bool
  var heat = [ProfileSite: ProfileHeat]()

  private func location(_ site: ProfileSite?) -> (String, Int) {
    guard let site, (1...Int(UInt32.max)).contains(site.line) else { return ("", 1) }
    let file = URL(fileURLWithPath: site.file, relativeTo: project.root).standardizedFileURL
    guard file.path.hasPrefix(project.root.path + "/"),
      let safe = try? project.local(project.relative(file)),
      exists(safe)
    else { return ("", 1) }
    return (safe.path, site.line)
  }

  private func row(
    _ category: String, _ label: String, _ detail: String, _ site: ProfileSite? = nil
  ) {
    if warningsOnly && category != "Warning" { return }
    let (path, line) = location(site)
    record(
      warningsOnly ? "R" : "p", category + " · " + String(label.prefix(440)),
      String(detail.prefix(800)), path, line)
  }

  private func budget(
    _ name: String, _ actual: Double, _ context: String, _ site: ProfileSite? = nil
  ) {
    guard let limit = budgets[name] else { return }
    let minimum = name.hasPrefix("min")
    let exceeds = minimum ? actual < limit : actual > limit
    if exceeds {
      row(
        "Warning", name,
        String(format: "%@   %g %@ %g", context, actual, minimum ? "<" : ">", limit), site)
    }
  }

  private func resources() {
    let measured = !snapshot.placed.isEmpty
    let owners = measured ? snapshot.placed : graph.synthesis
    var totals = snapshot.totals
    if !measured {
      for entries in owners.values {
        for (k, v) in entries { totals[k, default: 0] += v }
      }
    }
    if totals["LC"] != nil {
      totals["LUT"] = graph.synthesis.values.reduce(0) { $0 + ($1["LUT"] ?? 0) }
    }
    row("Summary", measured ? "Placed resources" : "Synthesis estimate", usage(totals))
    var counts = totals
    if !measured {
      row(
        "Summary", "No placed cell map",
        "Build a bitstream for physical attribution and memory packing")
      // Older builds retain aggregate resource utilization, even though
      // the per-instance post-route netlist was discarded.
      var routed = [String: Int]()
      for (type, data) in report["utilization"] as? [String: Object] ?? [:] {
        guard let used = data["used"] as? Int, used > 0, used <= 100_000_000 else { continue }
        let label: String?
        switch type {
        case "BSRAM": label = "BRAM"
        case "ICESTORM_LC": label = "LC"
        default: label = metric(type)
        }
        if let label { routed[label, default: 0] += used }
      }
      if !routed.isEmpty {
        row("Summary", "Routed totals", usage(routed))
        counts.merge(routed) { _, routed in routed }
      }
    }
    if totals["LC"] != nil {
      row("Summary", "iCE40", "LC is a physical logic cell. LUT count is from synthesis.")
    }
    for (name, count) in counts.sorted(by: { $0.key < $1.key }) {
      budget(name, Double(count), "Resources")
    }
    if !budgets.isEmpty {
      row(
        "Summary", "Budgets",
        budgets.keys.sorted().map {
          String(format: "%@ %g", $0, budgets[$0] ?? 0)
        }.joined(separator: " · "))
    }
    row(
      "Summary", "Attribution",
      "By surviving instance prefix · unassigned cells included in \(snapshot.top)")
    for (name, resources) in owners.sorted(by: { $0.key < $1.key }).prefix(512) {
      let instance = snapshot.instances[name]
      let site = instance.map { ProfileSite(file: $0.file, line: $0.line) }
      let title = name + (instance.map { " (\($0.module))" } ?? "")
      row("Module", title, usage(resources), site)
    }

    var assigned = 0.0
    var reserved = 0.0
    let siteBits = project.board?.ice == true ? 4096.0 : 18432.0
    for (name, count) in graph.memories.sorted(by: { $0.key < $1.key }).prefix(512) {
      let memory = snapshot.memory(name)
      let source = ProfileSite.parse(memory?.source, root: project.root)
      var detail = "\(count) mapped"
      if let sites = snapshot.memorySites[name], sites > 0 {
        detail += " · \(sites) " + (sites == 1 ? "site" : "sites")
        if let memory, memory.words > 0, memory.width > 0 {
          let capacity = Double(sites) * siteBits
          let declared = Double(memory.words) * Double(memory.width)
          detail += " · \(memory.words) × \(memory.width)"
          if declared <= capacity {
            let percent = 100 * declared / capacity
            assigned += declared
            reserved += capacity
            detail += String(format: " · %.1f%% full", percent)
            budget("minPackingPercent", percent, name, source)
            if percent < 50 {
              row(
                "Suggestion", name,
                "Check the port width and parallel reads. Compare narrower banks or distributed RAM.",
                source)
            }
          } else {
            detail += " · resized or partially mapped"
          }
        }
      }
      row("Memory", name, detail, source)
    }
    if reserved > 0 {
      row(
        "Memory", "Estimated packing",
        String(
          format: "%.1f%% · declared bits / capacity of matched sites, including parity",
          100 * assigned / reserved))
    }
  }

  private func history() {
    let history = snapshot.history.filter { $0.routed == snapshot.routed }
    if let current = history.last, current.date == snapshot.date,
      let prior = history.dropLast().last
    {
      let deltas = (profileKinds + ["LC"]).compactMap { key -> String? in
        let now = current.used[key] ?? 0
        let old = prior.used[key] ?? 0
        guard now != old, now >= 0, old >= 0 else { return nil }
        return "\(key) \(now > old ? "+" : "")\(now - old)"
      }
      row(
        "History", "Resource change", deltas.isEmpty ? "Unchanged" : deltas.joined(separator: " · ")
      )
      for (clock, now) in current.clocks.sorted(by: { $0.key < $1.key }) {
        guard let old = prior.clocks[clock] else { continue }
        row("History", clock, String(format: "%+.3f MHz", now - old))
        budget("maxDropMHz", old - now, clock)
      }
    }
    let formatter = ISO8601DateFormatter()
    for entry in history.reversed().prefix(16) {
      guard abs(entry.date) < 253_402_300_800 else { continue }
      let date = formatter.string(from: Date(timeIntervalSince1970: entry.date))
      let speed = entry.clocks.values.min().map { String(format: " · %.2f MHz", $0) } ?? ""
      let seed = entry.seed.map { " · seed \($0)" } ?? ""
      row("History", date, usage(entry.used) + speed + seed)
    }
  }

  private mutating func logic() {
    if graph.unresolved > 0 {
      row(
        "Warning", "Combinational feedback",
        "\(graph.unresolved) cells in or downstream of a cycle excluded from depth")
    }
    let depth = graph.nodes.filter { $0.depth > 0 }.sorted {
      if $0.depth != $1.depth { return $0.depth > $1.depth }
      return $0.signal < $1.signal
    }
    if let peak = depth.first {
      row(
        "Summary", "Logic depth",
        "\(peak.depth) mapped stages · registers, memory and black boxes end a path", peak.source)
      budget("maxDepth", Double(peak.depth), peak.signal, peak.source)
      if peak.depth >= 8,
        let stage = depth.first(where: { $0.source != nil && $0.depth == peak.depth })
      {
        row(
          "Suggestion", "Deep cone",
          "Check \(stage.signal) for a pipeline boundary after the longest logic chain. Verify data and control latency.",
          stage.source)
      }
    }
    for node in depth.prefix(48) {
      row("Depth", node.signal, "\(node.depth) levels · \(node.type)", node.source)
    }
    for kind in ["FF", "LUT"] {
      let drivers = graph.nodes.filter { metric($0.type) == kind && $0.loads > 0 }
        .sorted { $0.loads == $1.loads ? $0.signal < $1.signal : $0.loads > $1.loads }
      if let peak = drivers.first {
        row(
          "Summary", "Peak \(kind) fanout", "\(peak.loads) sink pins · \(peak.signal)", peak.source)
        budget("maxFanout", Double(peak.loads), peak.signal, peak.source)
        if peak.loads >= 64 {
          row(
            "Suggestion", "\(kind) fanout",
            "Check placement of \(peak.signal) before replicating this driver near groups of loads.",
            peak.source)
        }
      }
      for node in drivers.prefix(32) {
        row("Fanout", node.signal, "\(node.loads) loads · \(node.type)", node.source)
      }
    }
    for node in graph.nodes {
      guard let src = node.source else { continue }
      let driver = metric(node.type)
      let loads = driver == "FF" || driver == "LUT" ? node.loads : 0
      if loads == 0 && node.depth == 0 { continue }
      var sample = heat[src] ?? ProfileHeat()
      sample.levels = max(sample.levels, node.depth)
      sample.fanout = max(sample.fanout, loads)
      heat[src] = sample
    }
  }

  // Where mapping retained an RTL expression, name its result instead
  // of asking the user to register a technology-specific carry net.
  private func pipelineTarget(_ site: ProfileSite, fallback: String) -> String {
    let (path, line) = location(site)
    guard let file = project.files.first(where: { $0.path == path }),
      let size = try? file.resourceValues(forKeys: [.fileSizeKey]).fileSize, size < 8 << 20
    else { return fallback }
    let lines = read(file).split(separator: "\n", omittingEmptySubsequences: false)
    guard line > 0 && line <= lines.count else { return fallback }
    let text = String(lines[line - 1]).components(separatedBy: "//")[0]
    guard let match = matches(#"\b([\w.]+)\s*(?:<=|=(?!=))\s*([^;]+);"#, text).first else {
      return fallback
    }
    return "\(match[1]) after \(match[2].prefix(96))"
  }

  private mutating func timing() {
    for (clock, data) in (report["fmax"] as? [String: Object] ?? [:]).sorted(by: { $0.key < $1.key }
    ) {
      guard let mhz = data["achieved"] as? Double else { continue }
      let target = data["constraint"] as? Double ?? 0
      row("Timing", clock, String(format: "%.2f MHz · target %.2f MHz", mhz, target))
      budget("minMHz", mhz, clock)
      if mhz < target { row("Warning", clock, "Timing target missed") }
    }
    let sites = Dictionary(
      uniqueKeysWithValues: graph.nodes.compactMap { node in
        node.source.map { (node.name, $0) }
      })
    for critical in (report["critical_paths"] as? [Object] ?? []).prefix(32) {
      let hops = critical["path"] as? [Object] ?? []
      let from = critical["from"] as? String ?? "?"
      let to = critical["to"] as? String ?? "?"
      var arrival = 0.0
      var routing = 0.0
      var points = [(ProfileSite, Double, String)]()
      var visited = Set<ProfileSite>()
      for hop in hops {
        let delay = hop["delay"] as? Double ?? 0
        arrival += delay
        if hop["type"] as? String == "routing" { routing += delay }
        let cell = (hop["from"] as? Object)?["cell"] as? String ?? ""
        let net = hop["net"] as? String ?? cell
        let sources = (hop["sources"] as? [String] ?? []).compactMap {
          ProfileSite.parse($0, root: project.root)
        }
        let candidates = sources.isEmpty ? sites[cell].map { [$0] } ?? [] : sources
        for src in candidates where visited.insert(src).inserted {
          points.append((src, arrival, net))
        }
      }
      guard arrival > 0, arrival.isFinite else { continue }
      row(
        "Timing", from + " → " + to, String(format: "%.3f ns · %.3f ns routing", arrival, routing))
      for (src, time, net) in points.prefix(128) {
        var entry = heat[src] ?? ProfileHeat()
        if entry.arrival < time {
          entry.arrival = time
          entry.path = arrival
        }
        heat[src] = entry
        let label = URL(fileURLWithPath: src.file).lastPathComponent + ":\(src.line)"
        row("Timing", label, String(format: "%.3f ns arrival · ", time) + net, src)
      }
      if from == to, !from.contains("async"),
        let candidate = points.filter({ $0.1 > 0 && $0.1 < arrival })
          .min(by: { abs($0.1 - arrival / 2) < abs($1.1 - arrival / 2) })
      {
        let (src, time, net) = candidate
        let detail =
          String(format: "At %.3f / %.3f ns, consider registering ", time, arrival)
          + pipelineTarget(src, fallback: net)
          + ". Align valid and enable, then rerun timing and tests."
        row(
          "Suggestion",
          "Pipeline at \(URL(fileURLWithPath:src.file).lastPathComponent):\(src.line)", detail, src)
      }
    }
  }

  mutating func emit() {
    resources()
    history()
    logic()
    timing()
    if warningsOnly { return }
    let maxDepth = Double(max(1, heat.values.map(\.levels).max() ?? 1))
    let maxLoads = Double(max(1, heat.values.map(\.fanout).max() ?? 1))
    let scores = heat.mapValues { sample -> Int in
      let severity = max(
        Double(sample.levels) / maxDepth, Double(sample.fanout) / maxLoads,
        sample.path > 0 ? sample.arrival / sample.path : 0)
      return max(1, Int((min(1, severity) * 100).rounded()))
    }
    if heat.count > 4096 {
      row("Warning", "Overlay limited", "Showing the hottest 4,096 RTL lines")
    }
    let hottest = scores.sorted { $0.value == $1.value ? $0.key < $1.key : $0.value > $1.value }
    for (site, score) in hottest.prefix(4096).sorted(by: { $0.key < $1.key }) {
      let (file, line) = location(site)
      if !file.isEmpty, let entry = heat[site] {
        record("t", String(score), entry.label, file, line)
      }
    }
  }
}

extension Project {
  func profile(warningsOnly: Bool = false) throws {
    let budgets = try profileBudgets()
    let file = try local(".gyr/fpga/design.json")
    guard exists(file) else {
      throw Failure("Run Synthesize or Build before profiling this design")
    }
    guard let net = try json(file, max: 256 << 20) as? Object,
      let modules = net["modules"] as? [String: Object],
      let module = modules[top]
    else { throw Failure("No synthesized module \(top). Rebuild this design.") }
    var snapshot = (try? ProfileSnapshot.load(self)) ?? ProfileSnapshot(project: self)
    guard snapshot.top == top && snapshot.board == (board?.name ?? ""),
      abs(snapshot.date - profileDate(file)) < 0.001
    else { throw Failure("Profile belongs to a different build. Rebuild the design.") }
    let reportFile = try local(".gyr/fpga/report.json")
    let legacy = !exists(output.appendingPathComponent("profile.json"))
    let hasTiming = (snapshot.routed || legacy) && profileDate(reportFile) >= snapshot.date
    let report = hasTiming ? (try json(reportFile) as? Object ?? [:]) : [:]
    if !warningsOnly && files.contains(where: { profileDate($0) > snapshot.date }) {
      record(
        "p", "Warning · Edited RTL", "Showing the last build. Rebuild to refresh source links.")
    }
    let graph = try ProfileGraph(module: module, project: self, snapshot: &snapshot)
    var result = ProfileReport(
      project: self, snapshot: snapshot, graph: graph, report: report,
      budgets: budgets, warningsOnly: warningsOnly)
    result.emit()
  }
}
