// Gyr Code's macOS FPGA worker. Each tool runs with literal arguments.
// The editor starts a separate worker for builds and for language service.
import Foundation

typealias Object = [String: Any]
var fm: FileManager { FileManager.default }
let env = ProcessInfo.processInfo.environment
let tools =
  [
    env["GYR_FPGA_BIN"],
    fm.homeDirectoryForCurrentUser.appendingPathComponent(".bin/oss-cad-suite/bin").path,
    "/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin",
  ].compactMap { $0 }
  + (env["PATH"] ?? "").split(separator: ":").map(String.init).filter { $0.hasPrefix("/") }
struct Failure: LocalizedError {
  var errorDescription: String?
  init(_ text: String) { errorDescription = text }
}
func executable(_ name: String) throws -> URL {
  if name.hasPrefix("/") { return URL(fileURLWithPath: name) }
  for dir in tools where dir.hasPrefix("/") {
    let path = URL(fileURLWithPath: dir).appendingPathComponent(name)
    if fm.isExecutableFile(atPath: path.path) { return path }
  }
  throw Failure("Cannot find \(name). Install OSS CAD Suite or set GYR_FPGA_BIN.")
}

func json(_ url: URL, max: Int = 64 << 20) throws -> Any {
  guard try url.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0 <= max else {
    throw Failure("\(url.lastPathComponent) exceeds the \(max >> 20) MiB limit")
  }
  return try JSONSerialization.jsonObject(with: Data(contentsOf: url))
}

func record(
  _ kind: String, _ name: String, _ detail: String = "", _ path: String = "", _ line: Int = 1
) {
  let fields = [kind, name, detail, path, String(line)].map {
    $0.replacingOccurrences(of: "\t", with: " ").replacingOccurrences(of: "\n", with: " ")
      .replacingOccurrences(of: "\r", with: "")
  }
  print(fields.joined(separator: "\t"))
}

func matches(_ pattern: String, _ s: String) -> [[String]] {
  guard let regex = try? NSRegularExpression(pattern: pattern) else { return [] }
  let text = s as NSString
  return regex.matches(in: s, range: NSRange(location: 0, length: text.length)).map { match in
    (0..<match.numberOfRanges).map { i in
      let range = match.range(at: i)
      return range.location == NSNotFound ? "" : text.substring(with: range)
    }
  }
}

func read(_ url: URL) -> String { (try? String(contentsOf: url, encoding: .utf8)) ?? "" }
func exists(_ url: URL) -> Bool { fm.fileExists(atPath: url.path) }

struct Profile {
  let name: String
  let chip: String
  let package: String
  let frequency: Int
  var ice: Bool { chip == "up5k" }
  var gowin: Bool { chip == "GW5A-LV25MG121NES" }
  var ext: String { gowin ? "cst" : ice ? "pcf" : "lpf" }
  var image: String { gowin ? "top.fs" : ice ? "top.bin" : "top.bit" }
  static let primer = Profile(
    name: "Tang Primer 25K", chip: "GW5A-LV25MG121NES", package: "MBGA121N", frequency: 50)
  static let boards = [
    Profile(name: "iCEBreaker", chip: "up5k", package: "sg48", frequency: 12),
    Profile(name: "ULX3S-25F", chip: "25k", package: "CABGA381", frequency: 25),
    Profile(name: "ULX3S-45F", chip: "45k", package: "CABGA381", frequency: 25),
    Profile(name: "ULX3S-85F", chip: "85k", package: "CABGA381", frequency: 25),
    primer,
  ]
  func pins() -> Set<String> {
    if gowin {
      // Apicula GW5A-25A MBGA121N package balls. Leave JTAG, DONE,
      // RECONFIG_N and READY under control of the configuration logic.
      let pins = """
        A1 A10 A11 B2 B3 B10 B11 C2 C3 C10 C11 D1 D5 D6 D10 D11
        E1 E2 E3 E4 E5 E6 E7 E10 E11 F1 F2 F5 F6 F7 G1 G2 G4 G5 G7 G8 G10 G11
        H1 H2 H4 H5 H7 H8 H10 H11 J1 J2 J4 J5 J7 J8 J10 J11
        K1 K2 K4 K5 K6 K7 K8 K9 K10 K11 L1 L2 L3 L4 L5 L6 L7 L8 L9 L10 L11
        """
      return Set(pins.split(whereSeparator: \.isWhitespace).map(String.init))
    }
    for dir in tools {
      let share = URL(fileURLWithPath: dir).deletingLastPathComponent().appendingPathComponent(
        "share")
      if ice {
        let db = read(share.appendingPathComponent("icebox/chipdb-5k.txt"))
        if let range = db.range(of: ".pins \(package)\n") {
          let rows = db[range.upperBound...].prefix(while: { $0 != "." })
          return Set(
            rows.split(separator: "\n").compactMap {
              $0.split(separator: " ").first.map(String.init)
            })
        }
      } else {
        let url = share.appendingPathComponent(
          "trellis/database/ECP5/LFE5U-\(chip.prefix(2))F/iodb.json")
        if let db = try? json(url) as? Object, let packages = db["packages"] as? Object,
          let pins = packages[package] as? Object
        {
          return Set(pins.keys)
        }
      }
    }
    return []
  }
}

let hdl = ["v", "sv"]
let headers = ["vh", "svh"]
let constraints = ["pcf", "lpf", "xdc", "cst", "sdc"]
struct Project {
  let root: URL
  let source: URL
  var settings: Object
  var files: [URL] = []
  var tests: [URL] = []
  var includes: [URL] = []
  var defines: [String] = []
  var top: String
  var tb: String
  var config: URL { root.appendingPathComponent("fpga.json") }
  static func mineLayout(at dir: URL) -> Bool {
    [
      "src/top.sv", "src/mc_server.sv", "src/mc_play.sv", "src/mc_worldgen.sv",
      "constraints/primer25k.cst",
    ].allSatisfy { exists(dir.appendingPathComponent($0)) }
  }
  var isMinePGA: Bool { Self.mineLayout(at: root) }
  var board: Profile? { Profile.boards.first { $0.name == settings["board"] as? String } }
  var output: URL { root.appendingPathComponent(".gyr/fpga") }
  var constraint: URL? {
    if let name = settings["constraints"] as? String { return root.appendingPathComponent(name) }
    if let b = board { return root.appendingPathComponent("top." + b.ext) }
    return nil
  }
  func relative(_ url: URL) -> String {
    let prefix = root.path + "/"
    let path = url.standardizedFileURL.path
    return path.hasPrefix(prefix) ? String(path.dropFirst(prefix.count)) : path
  }
  func local(_ name: String) throws -> URL {
    let url = root.appendingPathComponent(name).standardizedFileURL
    guard !name.isEmpty, !name.hasPrefix("/"), !name.contains("\0"), !name.contains("\n"),
      url.resolvingSymlinksInPath().path.hasPrefix(root.path + "/")
    else {
      throw Failure("Expected a path inside the FPGA project (\(name))")
    }
    return url
  }
  init(root folder: URL, source: URL, traceOnly: Bool = false) throws {
    self.source = source
    var base = folder.resolvingSymlinksInPath().standardizedFileURL
    // Finder can open an individual RTL, bench or constraints file without
    // supplying a workspace. A local configuration still takes precedence.
    if !traceOnly, ["src", "tb", "constraints"].contains(base.lastPathComponent),
      !exists(base.appendingPathComponent("fpga.json")),
      Self.mineLayout(at: base.deletingLastPathComponent())
    {
      base.deleteLastPathComponent()
    }
    var here = source.deletingLastPathComponent().resolvingSymlinksInPath().standardizedFileURL
    if !here.path.hasPrefix(base.path + "/") { here = base }
    while here.path != base.path && here.path != "/"
      && !exists(here.appendingPathComponent("fpga.json")) && !Self.mineLayout(at: here)
    {
      here.deleteLastPathComponent()
      if here.path == base.path { break }
    }
    root = URL(fileURLWithPath: here.path == "/" ? base.path : here.path, isDirectory: true)
    // Opening a recording must also work outside a buildable project.
    if traceOnly && ["vcd", "fst"].contains(source.pathExtension.lowercased()) {
      settings = [:]
      top = ""
      tb = ""
      return
    }
    let url = root.appendingPathComponent("fpga.json")
    let cfg: Object
    if exists(url) {
      guard let obj = try json(url, max: 1 << 20) as? Object else {
        throw Failure("Expected an object in fpga.json")
      }
      cfg = obj
    } else if Self.mineLayout(at: root) {
      cfg = [
        "board": Profile.primer.name, "top": "top", "constraints": "constraints/primer25k.cst",
        "frequencyMHz": 50, "includes": ["src"], "mspiAsGPIO": true,
      ]
    } else {
      cfg = [:]
    }
    settings = cfg
    top = cfg["top"] as? String ?? ""
    tb = cfg["testbench"] as? String ?? ""
    if traceOnly { return }
    if let simulator = cfg["simulator"] as? String, !["iverilog", "verilator"].contains(simulator) {
      throw Failure("Choose iverilog or verilator for simulator")
    }
    if let named = cfg["board"] as? String, board == nil { throw Failure("Unknown board \(named)") }
    for key in ["sources", "tests", "includes", "defines"]
    where cfg[key] != nil && !(cfg[key] is [String]) {
      throw Failure("Expected an array of names in fpga.json for \(key)")
    }
    if let explicit = cfg["sources"] as? [String] {
      files = try explicit.map(local)
      tests = try (cfg["tests"] as? [String] ?? []).map(local)
    } else if let walk = fm.enumerator(
      at: root, includingPropertiesForKeys: [.isDirectoryKey],
      options: [.skipsHiddenFiles, .skipsPackageDescendants])
    {
      var count = 0
      for case let item as URL in walk {
        let file = item.standardizedFileURL
        count += 1
        if count > 20000 || files.count + tests.count >= 512 {
          throw Failure("Set sources and tests in fpga.json for this large folder")
        }
        if ["build", "node_modules", "obj_dir", "vendor"].contains(file.lastPathComponent) {
          walk.skipDescendants()
          continue
        }
        if (try? file.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) == true {
          continue
        }
        let ext = file.pathExtension.lowercased()
        if hdl.contains(ext) {
          let stem = file.deletingPathExtension().lastPathComponent.lowercased()
          if stem == "tb" || stem.hasSuffix("_tb") || stem.hasPrefix("tb_")
            || stem.hasSuffix("_testbench")
          {
            tests.append(file)
          } else {
            files.append(file)
          }
        } else if headers.contains(ext) {
          if !includes.contains(file.deletingLastPathComponent()) {
            includes.append(file.deletingLastPathComponent())
          }
        } else if ["pcf", "lpf", "cst", "xdc"].contains(ext), settings["constraints"] == nil {
          settings["constraints"] = relative(file)
        }
      }
      files.sort { $0.path < $1.path }
      tests.sort { $0.path < $1.path }
    }
    if let dirs = cfg["includes"] as? [String] {
      includes = try dirs.map { $0 == "." ? root : try local($0) }
    }
    defines = cfg["defines"] as? [String] ?? []
    if let name = settings["constraints"] as? String { _ = try local(name) }
    for value in [top, tb] where !value.isEmpty && !value.isIdentifier {
      throw Failure("Invalid module name \(value)")
    }
    for value in defines
    where value.range(of: #"^[a-zA-Z_]\w*(=[a-zA-Z0-9_.'+-]+)?$"#, options: .regularExpression)
      == nil
    {
      throw Failure("Invalid define \(value)")
    }
    if top.isEmpty {
      let main =
        files.first { $0.deletingPathExtension().lastPathComponent == "top" }
        ?? (files.contains(source) ? source : files.first)
      if let main { top = moduleNames(read(main)).last ?? "" }
    }
    if tb.isEmpty, let test = tests.first { tb = moduleNames(read(test)).last ?? "" }
  }
  mutating func configure(_ choice: String) throws {
    let old = try? Data(contentsOf: config)
    if !choice.isEmpty {
      guard let profile = Profile.boards.first(where: { $0.name == choice }) else {
        throw Failure("Select a board")
      }
      if board?.name != choice {
        settings["frequencyMHz"] = profile.frequency
        if constraint?.pathExtension != profile.ext {
          settings["constraints"] = "top." + profile.ext
        }
      }
      settings["board"] = choice
    }
    settings["top"] = top
    settings["testbench"] = tb
    settings["sources"] = files.map(relative)
    settings["tests"] = tests.map(relative)
    settings["includes"] = includes.map { $0.path == root.path ? "." : relative($0) }
    settings["defines"] = defines
    if old == nil || !choice.isEmpty {
      guard !config.isSymlink else { throw Failure("Refusing to overwrite a linked project file") }
      try JSONSerialization.data(
        withJSONObject: settings, options: [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
      ).write(to: config, options: .atomic)
    }
    record("O", "Project settings", "", config.path)
  }
}
extension URL {
  var isSymlink: Bool {
    (try? resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) == true
  }
}
extension String {
  var isIdentifier: Bool {
    range(of: #"^[a-zA-Z_][a-zA-Z0-9_$]*$"#, options: .regularExpression) != nil
  }
}
func moduleNames(_ source: String) -> [String] {
  matches(#"(?m)^\s*module\s+(?:automatic\s+)?([a-zA-Z_]\w*)"#, source).map { $0[1] }
}
