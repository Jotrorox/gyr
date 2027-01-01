import Foundation

// Keep synthesis estimates and measured post-route results separate. In
// particular a RAM primitive need not occupy exactly one physical BSRAM.
struct BuildDashboard {
  let project: Project
  let board: Profile
  let file: URL
  let previous: Object

  init(project: Project, board: Profile, routing: Bool) {
    self.project = project
    self.board = board
    let url = project.output.appendingPathComponent(
      routing ? "timing-summary.json" : "synthesis-summary.json")
    file = url
    let data = (try? json(url, max: 1 << 20) as? Object) ?? [:]
    previous =
      data["board"] as? String == board.name && data["top"] as? String == project.top ? data : [:]
  }

  func save(_ summary: Object) throws {
    try JSONSerialization.data(withJSONObject: summary, options: [.prettyPrinted, .sortedKeys])
      .write(to: file, options: .atomic)
  }

  private func delta(_ key: String, _ amount: Int) -> String {
    guard let old = previous[key] as? Int, old >= 0 else { return "" }
    let change = amount - old
    if change == 0 { return "   unchanged" }
    return "   Δ \(change > 0 ? "+" : "")\(change)"
  }

  static func resource(_ kind: String) -> String? {
    if kind.hasPrefix("SB_LUT") || kind.hasPrefix("LUT") { return "LUT" }
    if kind.hasPrefix("SB_DFF") || kind.hasPrefix("DFF") || kind == "TRELLIS_FF" {
      return "Flip-flops"
    }
    if kind == "ALU" { return "ALU" }
    if kind.hasPrefix("SB_RAM") || kind.contains("DP16KD") || kind == "PDPW16KD"
      || ["SP", "DP", "SDP", "SPX9", "DPX9B", "SDPX9B", "ROM", "pROM", "pROMX9"].contains(kind)
    {
      return "BRAM"
    }
    if kind.hasPrefix("SB_MAC") || kind.hasPrefix("MULT") || kind == "ALU54B" { return "DSP" }
    return nil
  }

  private func cells(at url: URL, module: String) throws -> [String: Object] {
    guard let net = try json(url, max: 256 << 20) as? Object,
      let modules = net["modules"] as? Object,
      let top = modules[module] as? Object ?? modules["top"] as? Object,
      let cells = top["cells"] as? [String: Object]
    else { throw Failure("Missing \(module) cells in \(url.lastPathComponent)") }
    return cells
  }

  func synthesis(at url: URL, design: Design) throws -> Object {
    var summary: Object = ["top": project.top, "board": board.name]
    let cells = try cells(at: url, module: project.top)
    let labels = ["LUT", "Flip-flops", "ALU", "BRAM", "DSP"]
    var totals = [String: Int]()
    var byInstance = [String: [String: Int]]()
    var ram = [String: [String: Int]]()
    let prefix = project.top + "."
    var instances = [String: (String, Int)]()
    for (name, _, file, line) in design.hierarchy where name.hasPrefix(prefix) {
      instances[String(name.dropFirst(prefix.count))] = (file, line)
    }
    for (name, cell) in cells {
      guard let kind = cell["type"] as? String, let label = Self.resource(kind) else { continue }
      totals[label, default: 0] += 1
      // Find the closest retained hierarchy prefix after Yosys flattening.
      var key = name[...]
      while let i = key.lastIndex(of: ".") {
        key = key[..<i]
        if instances[String(key)] != nil { break }
      }
      let owner = instances[String(key)] == nil ? project.top : String(key)
      byInstance[owner, default: [:]][label, default: 0] += 1
      if label == "BRAM" {
        var mem = name[...]
        while let i = mem.lastIndex(of: "."), Int(mem[mem.index(after: i)...]) != nil {
          mem = mem[..<i]
        }
        ram[String(mem), default: [:]][kind, default: 0] += 1
      }
    }
    record("R", "Synthesis", "\(board.name)  ·  \(project.top)")
    for label in labels {
      let n = totals[label, default: 0]
      summary[label] = n
      record("R", label, "\(n)" + delta(label, n))
    }
    if !byInstance.isEmpty { record("R", "Cells by instance", "Flattened names  ·  estimates") }
    for key in byInstance.keys.sorted().prefix(256) {
      let counts = byInstance[key] ?? [:]
      let desc = labels.compactMap { label in counts[label].map { "\($0) \(label)" } }.joined(
        separator: "  ·  ")
      let target = instances[key]
      record("R", key, desc, target?.0 ?? "", target?.1 ?? 1)
    }
    if !ram.isEmpty { record("R", "Inferred memories", "Primitive counts before packing") }
    for (name, types) in ram.sorted(by: { $0.key < $1.key }).prefix(256) {
      record("R", name, types.map { "\($0.value) × \($0.key)" }.sorted().joined(separator: "  ·  "))
    }
    return summary
  }

  func placement(report: Object, summary: inout Object) {
    for (clock, timing) in (report["fmax"] as? [String: Object] ?? [:]).sorted(by: {
      $0.key < $1.key
    }) {
      guard let achieved = timing["achieved"] as? Double, let goal = timing["constraint"] as? Double
      else { continue }
      let key = "frequency:" + clock
      summary[key] = achieved
      var label = String(
        format: "%@    %.2f / %.2f MHz", achieved >= goal ? "PASS" : "FAIL", achieved, goal)
      if let before = previous[key] as? Double {
        let diff = achieved - before
        label += String(format: "   Δ %+.2f MHz", diff)
        if diff < -0.005 {
          record("R", "Timing regression", String(format: "%@ fell by %.2f MHz", clock, -diff))
        }
      }
      record("R", clock, label)
    }
    for (name, row) in (report["utilization"] as? [String: Object] ?? [:]).sorted(by: {
      $0.key < $1.key
    }) {
      guard let used = row["used"] as? Int, let available = row["available"] as? Int else {
        continue
      }
      let key = "routed:" + name
      summary[key] = used
      if used == 0 && (previous[key] as? Int ?? 0) == 0 { continue }
      record("R", name, "\(used) / \(available)" + delta(key, used))
      if (name.contains("RAM") || name.contains("EBR")) && available > 0
        && Double(used) / Double(available) >= 0.9
      {
        record("R", "Memory pressure", "\(available - used) \(name) sites free")
      }
    }
    for crit in report["critical_paths"] as? [Object] ?? [] {
      let path = crit["path"] as? [Object] ?? []
      let delay = path.compactMap { $0["delay"] as? Double }.reduce(0, +)
      let routing = path.filter { $0["type"] as? String == "routing" }.compactMap {
        $0["delay"] as? Double
      }.reduce(0, +)
      record(
        "R", "\(crit["from"] ?? "") → \(crit["to"] ?? "")",
        String(format: "%.3f ns · %.3f ns routing", delay, routing))
      var emitted = Set<String>()
      // Dedicated carry wires often report zero interconnect delay. Show
      // the arrival time at that RTL location along the critical path.
      var arrival = 0.0
      for hop in path {
        arrival += hop["delay"] as? Double ?? 0
        for loc in hop["sources"] as? [String] ?? [] {
          guard let m = matches(#"^(.*):(\d+)"#, loc).first else { continue }
          let url = URL(fileURLWithPath: m[1], relativeTo: project.root).standardizedFileURL
          guard url.path.hasPrefix(project.root.path + "/"), emitted.insert(loc).inserted else {
            continue
          }
          let line = Int(m[2]) ?? 1
          let label = String(format: "%.3f ns arrival", arrival)
          record(
            "R", "  " + (hop["net"] as? String ?? "logic"),
            "\(project.relative(url)):\(line)   \(label)", url.path, line)
        }
      }
    }
  }

  // Aggregate nextpnr BEL coordinates into a 64×64 view. Gowin uses XnYm
  // while iCE40 and ECP5 use Xn/Ym. Dedicated resources take precedence
  // over logic density in a shared bin.
  func floorplan(at url: URL, profile: inout ProfileSnapshot) throws {
    if !exists(url) { return }
    let cells = try cells(at: url, module: "top")
    var points = [(Int, Int, UInt8)]()
    var width = 1
    var height = 1
    for (name, cell) in cells {
      guard let bel = (cell["attributes"] as? Object)?["NEXTPNR_BEL"] as? String,
        bel.first == "X", let yMark = bel.firstIndex(of: "Y"),
        let x = Int(bel.dropFirst().prefix(while: \.isNumber)),
        let y = Int(bel[bel.index(after: yMark)...].prefix(while: \.isNumber)),
        (0...65535).contains(x),
        (0...65535).contains(y)
      else { continue }
      let type = cell["type"] as? String ?? ""
      profile.place(name, type: type, cell: cell)
      let id: UInt8
      switch Self.resource(type) {
      case "BRAM": id = 3
      case "DSP": id = 2
      default:
        if type == "ICESTORM_RAM" {
          id = 3
        } else if type == "ICESTORM_DSP" {
          id = 2
        } else {
          id = type.contains("IO") || type.hasSuffix("BUF") ? 1 : 0
        }
      }
      points.append((x, y, id))
      width = max(width, x)
      height = max(height, y)
    }
    guard !points.isEmpty else { return }
    var count = Array(repeating: 0, count: 4096)
    var special = Array(repeating: UInt8(0), count: 4096)
    for (x, y, id) in points {
      let i = (y * 63 / height) * 64 + x * 63 / width
      count[i] += 1
      special[i] = max(special[i], id)
    }
    let peak = count.max() ?? 1
    let symbols = Array("0IDB".utf8)
    for y in 0..<64 {
      let row = (y * 64..<(y + 1) * 64).map { i in
        special[i] == 0 ? 48 + UInt8((count[i] * 5 + peak - 1) / peak) : symbols[Int(special[i])]
      }
      record("Y", String(y), String(decoding: row, as: UTF8.self))
    }
  }
}
