import Foundation

// Bundles keep data in Resources. Standalone worker builds can install
// the same scripts next to the executable.
func bundledScript(_ name: String) throws -> URL {
  let binary = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath()
    .deletingLastPathComponent()
  let candidates = [
    binary.deletingLastPathComponent().appendingPathComponent("Resources").appendingPathComponent(
      name),
    binary.appendingPathComponent(name),
  ]
  guard let script = candidates.first(where: exists) else {
    throw Failure("Cannot find \(name) in Gyr Code resources")
  }
  return script
}

// No shell or terminal escape sequences in the editor's record stream.
// A separate process owns each long job. Forward cancellation and bound its log.
func run(
  _ tool: String, _ arguments: [String], cwd: URL, quiet: Bool = false, seconds: Int = 180,
  allowFailure: Bool = false, interactive: Bool = false, onLine: ((String) -> Void)? = nil
) throws -> Int32 {
  let child = Process()
  child.executableURL = try executable(tool)
  child.currentDirectoryURL = cwd
  child.arguments = arguments
  child.environment = env.merging(["PATH": tools.joined(separator: ":")]) { _, new in new }
  child.standardInput = interactive ? FileHandle.standardInput : FileHandle.nullDevice
  let pipe = Pipe()
  child.standardOutput = quiet ? FileHandle.nullDevice : pipe.fileHandleForWriting
  child.standardError = child.standardOutput
  if !quiet {
    record("L", "› " + tool + " " + arguments.joined(separator: " "))
    fflush(stdout)
  }
  try child.run()
  try pipe.fileHandleForWriting.close()
  let handle = pipe.fileHandleForReading
  let fd = handle.fileDescriptor
  _ = fcntl(fd, F_SETFL, O_NONBLOCK)
  let deadline = ProcessInfo.processInfo.systemUptime + Double(seconds)
  var pending = Data()
  var total = 0
  var buffer = [UInt8](repeating: 0, count: 16384)
  func log(_ bytes: Data) {
    let line = String(decoding: bytes, as: UTF8.self)
    onLine?(line)
    if let marker = matches(#"(?:Time:\s*|^\[)([0-9]+)(?:\s+Scope:|\]\s*%Error)"#, line).first {
      record("A", marker[1], line)
    }
    let match = matches(
      #"^(?:(?:FATAL|ERROR|WARNING|%Error):\s+|\[\d+\]\s+%Error:\s+)?(.+?\.(?:svh?|vh?|pcf|lpf)):(\d+)(?:[.:]|\s)"#,
      line
    ).first
    let path =
      match.map { URL(fileURLWithPath: $0[1], relativeTo: cwd).standardizedFileURL.path } ?? ""
    record("L", line, "", path, match.flatMap { Int($0[2]) } ?? 1)
  }
  repeat {
    let n = Darwin.read(fd, &buffer, buffer.count)
    if n > 0 {
      total += n
      if total <= 6 << 20 {
        pending.append(contentsOf: buffer.prefix(n))
        while let i = pending.firstIndex(of: 10) {
          log(pending.prefix(upTo: i))
          pending.removeSubrange(...i)
        }
        if pending.count > 16384 {
          log(pending)
          pending.removeAll()
        }
        fflush(stdout)
      }
    } else if child.isRunning {
      usleep(10000)
    } else {
      break
    }
    if ProcessInfo.processInfo.systemUptime > deadline || cancelled {
      let pid = child.processIdentifier
      if child.isRunning {
        let target = getpgid(pid) == pid ? -pid : pid
        kill(target, SIGTERM)
        usleep(100000)
        if child.isRunning { kill(target, SIGKILL) }
      }
      child.waitUntilExit()
      throw Failure(cancelled ? "Stopped" : "\(tool) exceeded \(seconds) seconds")
    }
  } while true
  if !pending.isEmpty { log(pending) }
  if total > 6 << 20 { record("L", "Log truncated at 6 MiB") }
  child.waitUntilExit()
  if child.terminationStatus != 0 && !quiet && !allowFailure {
    throw Failure("\(tool) failed (exit \(child.terminationStatus))")
  }
  return child.terminationStatus
}

extension Project {
  func show(_ design: Design) {
    record("B", board?.name ?? "Select board", top, root.path)
    for (name, detail, path, line) in design.hierarchy { record("H", name, detail, path, line) }
    for f in files { record("F", f.lastPathComponent, "Design", f.path) }
    for f in tests { record("F", f.lastPathComponent, "Simulation", f.path) }
    if let constraint { record("F", constraint.lastPathComponent, "Constraints", constraint.path) }
    for f in ((try? fm.contentsOfDirectory(at: output, includingPropertiesForKeys: nil)) ?? [])
      .sorted(by: { $0.path < $1.path })
    {
      if ["vcd", "fst", "bit", "bin", "fs", "json"].contains(f.pathExtension) {
        record("F", f.lastPathComponent, "Output", f.path)
      }
    }
    for name in design.pins {
      record("P", name, design.assignments[name] ?? "Unassigned", constraint?.path ?? "")
    }
    for name in design.physical.sorted(by: { $0.localizedStandardCompare($1) == .orderedAscending })
    { record("K", name) }
    for issue in design.issues {
      record(
        "L", (issue.severity == 1 ? "Error · " : "Warning · ") + issue.message,
        "\(relative(URL(fileURLWithPath: issue.path))):\(issue.line)", issue.path, issue.line)
    }
  }

  func assign(_ name: String, to pin: String, design: Design) throws {
    guard let board, let constraint, constraint.pathExtension == board.ext, !constraint.isSymlink,
      design.pins.contains(name), design.physical.contains(pin),
      matches(#"^[a-zA-Z_]\w*(?:\[-?\d+\])?$"#, name).count == 1
    else {
      throw Failure("Choose a valid port, board and package pin first")
    }
    guard !design.assignments.contains(where: { $0.key != name && $0.value == pin }) else {
      throw Failure("Pin \(pin) is in use")
    }
    var lines =
      exists(constraint)
      ? try String(contentsOf: constraint, encoding: .utf8).components(separatedBy: "\n") : []
    let assignment =
      board.gowin
      ? "IO_LOC \"\(name)\" \(pin);"
      : board.ice ? "set_io \(name) \(pin)" : "LOCATE COMP \"\(name)\" SITE \"\(pin)\";"
    if let i = lines.firstIndex(where: {
      pinPair($0.trimmingCharacters(in: .whitespaces))?.0 == name
    }),
      let old = design.assignments[name],
      let range = lines[i].range(
        of: old, options: .backwards,
        range: lines[i]
          .startIndex..<(lines[i].firstIndex(where: { $0 == "#" || $0 == ";" || $0 == "/" })
          ?? lines[i].endIndex))
    {
      lines[i].replaceSubrange(range, with: pin)
    } else {
      if lines.last == "" { lines.removeLast() }
      lines += [assignment, ""]
    }
    try fm.createDirectory(
      at: constraint.deletingLastPathComponent(), withIntermediateDirectories: true)
    try lines.joined(separator: "\n").write(to: constraint, atomically: true, encoding: .utf8)
    record("L", "Assigned \(name) to \(pin)", "", constraint.path)
  }

  func prepare() throws {
    guard !root.appendingPathComponent(".gyr").isSymlink, !output.isSymlink else {
      throw Failure("Linked build directory")
    }
    try fm.createDirectory(at: output, withIntermediateDirectories: true)
  }
}
