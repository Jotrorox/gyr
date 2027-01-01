import Foundation

enum HDLPhase: String {
  case simulation, synthesis, lint
}

extension Project {
  func diagnosticOption(_ key: String, default fallback: Bool) throws -> Bool {
    guard let value = settings[key] else { return fallback }
    guard let number = value as? NSNumber, CFGetTypeID(number) == CFBooleanGetTypeID() else {
      throw Failure("Expected true or false in fpga.json for \(key)")
    }
    return number.boolValue
  }

  // Keep the shared project immutable. Selected-phase macros replace a
  // shared macro with the same name, avoiding tool-specific redefinitions.
  func configured(for phase: HDLPhase) throws -> Project {
    var config = self
    func strings(_ suffix: String) throws -> [String] {
      let key = phase.rawValue + suffix
      guard let value = settings[key] else { return [] }
      guard let values = value as? [String] else {
        throw Failure("Expected an array of names in fpga.json for \(key)")
      }
      return values
    }
    for path in try strings("Includes") {
      let url = path == "." ? root : try local(path)
      if !config.includes.contains(url) { config.includes.append(url) }
    }
    for value in try strings("Defines") {
      guard
        value.range(of: #"^[a-zA-Z_]\w*(=[a-zA-Z0-9_.'+-]+)?\z"#, options: .regularExpression)
          != nil
      else {
        throw Failure("Invalid \(phase.rawValue) define \(value)")
      }
      let key = value.prefix { $0 != "=" }
      config.defines.removeAll { $0.prefix { $0 != "=" } == key }
      config.defines.append(value)
    }
    return config
  }

  func preferredTestbench(overlays: [String: String] = [:]) -> String {
    let stem = source.deletingPathExtension().lastPathComponent
    func module(_ file: URL) -> String? {
      let names = moduleNames(overlays[file.path] ?? read(file))
      let base = file.deletingPathExtension().lastPathComponent
      return names.first { $0 == base } ?? names.first { $0 == tb } ?? names.last
    }
    if let current = tests.first(where: { $0.path == source.path }), let name = module(current) {
      return name
    }
    let name = isMinePGA && stem == "mc_play" ? "mc_server" : stem
    for candidate in ["tb_" + name, name + "_tb", name + "_testbench"] {
      if let file = tests.first(where: { $0.deletingPathExtension().lastPathComponent == candidate }
      ),
        let bench = module(file)
      {
        return bench
      }
    }
    return tb
  }
}

extension Design {
  mutating func readSlangIssues(_ url: URL, project: Project, initialDriversOnly: Bool = false)
    throws
  {
    guard let entries = try json(url) as? [Object] else {
      throw Failure("Invalid Slang diagnostics")
    }
    for item in entries {
      let code = item["code"] as? String ?? ""
      if initialDriversOnly && code != "MultipleAlwaysAssigns" { continue }
      let loc = matches(#"^(.*):(\d+):(\d+)$"#, item["location"] as? String ?? "").first
      let file = loc.map { original($0[1], project.root) } ?? project.source.path
      let id = (item["optionName"] as? String) ?? code
      let severity = item["severity"] as? String
      var msg = "Slang" + (id.isEmpty ? "" : " [\(id)]") + " · "
      if initialDriversOnly { msg += "Initial driver compatibility · " }
      msg += item["message"] as? String ?? "Compiler diagnostic"
      if let note = (item["notes"] as? [Object])?.first,
        let location = matches(#"^(.*):(\d+):(\d+)$"#, note["location"] as? String ?? "").first
      {
        let source = URL(fileURLWithPath: original(location[1], project.root))
        msg +=
          " · \(note["message"] as? String ?? "see") \(project.relative(source)):\(location[2])"
      }
      let signal = (item["symbolPath"] as? String)?.split(separator: ".").last.map(String.init)
      issues.append(
        Issue(
          path: file, line: loc.flatMap { Int($0[2]) } ?? 1,
          column: loc.flatMap { Int($0[3]) } ?? 1,
          message: msg, severity: initialDriversOnly || severity == "warning" ? 2 : 1,
          initialDriver: initialDriversOnly ? signal : nil))
    }
  }
}
