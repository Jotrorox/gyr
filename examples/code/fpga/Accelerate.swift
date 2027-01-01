import CryptoKit
import Foundation

// Length-prefix every component so concatenations of paths and contents cannot
// alias. Cache validation uses file bytes, including newly shadowed headers.
struct SimulationDigest {
  private var digest = SHA256()

  mutating func add(_ bytes: Data) {
    var count = UInt64(bytes.count).littleEndian
    withUnsafeBytes(of: &count) { digest.update(bufferPointer: $0) }
    digest.update(data: bytes)
  }
  mutating func add(_ text: String) { add(Data(text.utf8)) }
  mutating func add(file: URL) throws {
    guard try file.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true else {
      throw Failure("Expected a regular file at \(file.lastPathComponent)")
    }
    add(try Data(contentsOf: file, options: .mappedIfSafe))
  }
  func value() -> String { digest.finalize().map { String(format: "%02x", $0) }.joined() }
  static func checksum(_ file: URL) throws -> String {
    var digest = Self()
    try digest.add(file: file)
    return digest.value()
  }
}

// Follow ordinary module, package and interface references, headers, staged
// inputs and literal memory files. Token matches deliberately overapproximate
// dependencies, e.g. a function with the same name as a module.
struct SimulationDependencies {
  private var declarations: [String: Set<URL>] = [:]
  private let project: Project

  // An "interface" mentioned in a comment must not declare a type, nor
  // should names in assertion messages connect unrelated designs.
  private static func stripped(_ text: String, keepStrings: Bool = false) -> String {
    text.replacingOccurrences(
      of: #"(?s)("(?:\\.|[^"\\])*")|/\*.*?\*/|//[^\n]*"#,
      with: keepStrings ? "$1 " : " ", options: .regularExpression)
  }

  init(_ project: Project) {
    self.project = project
    for url in project.files + project.tests {
      for row in matches(
        #"\b(?:module|interface|package)\s+(?:(?:automatic|static)\s+)?([a-zA-Z_][a-zA-Z0-9_$]*)"#,
        Self.stripped(read(url)))
      {
        declarations[row[1], default: []].insert(url)
      }
    }
  }

  func inputs(_ bench: TestBench, _ options: SimulationOptions) -> Set<URL> {
    var inputs = Set<URL>()
    var queue = [bench.file]
    while let file = queue.popLast() {
      if !inputs.insert(file).inserted { continue }
      let raw = read(file)
      let text = Self.stripped(raw, keepStrings: true)
      let code = Self.stripped(raw)
      for token in Set(code.split { !$0.isLetter && !$0.isNumber && $0 != "_" && $0 != "$" }) {
        if let urls = declarations[String(token)] {
          queue.append(contentsOf: urls.filter { !inputs.contains($0) })
        }
      }
      for row in matches(#"\x60include\s+"([^"]+)""#, text) {
        for dir in project.includes + [file.deletingLastPathComponent(), project.root] {
          let path = dir.appendingPathComponent(row[1]).standardizedFileURL
          if path.resolvingSymlinksInPath().path.hasPrefix(project.root.path + "/"), exists(path) {
            queue.append(path)
          }
        }
      }
      for row in matches(#"\$readmem[bh]\s*\(\s*"([^"]+)""#, text) {
        let path = (options.directory ?? project.root).appendingPathComponent(row[1])
          .standardizedFileURL
        if path.resolvingSymlinksInPath().path.hasPrefix(project.root.path + "/") {
          inputs.insert(path)
        }
      }
      // MinePGA passes ROM paths as string parameters to $readmemh.
      // A regenerated ROM can change the run while leaving the image valid.
      if project.isMinePGA {
        for row in matches(#""(src/[a-zA-Z0-9_]+\.hex)""#, text) {
          inputs.insert(project.root.appendingPathComponent(row[1]))
        }
      }
    }
    for path in options.staged {
      if let file = try? project.local(path) { inputs.insert(file) }
    }
    if project.isMinePGA && ["tb_mc_server", "tb_mc_worldgen"].contains(bench.name) {
      inputs.insert(project.root.appendingPathComponent("tools/gen_world.py"))
    }
    return inputs
  }

  func signature(_ bench: TestBench, _ options: SimulationOptions) throws -> String {
    var digest = SimulationDigest()
    digest.add(bench.name)
    digest.add(try JSONSerialization.data(withJSONObject: project.settings, options: .sortedKeys))
    for file in inputs(bench, options).sorted(by: { $0.path < $1.path }) {
      digest.add(project.relative(file))
      try digest.add(file: file)
    }
    return digest.value()
  }
}

// Only cache a compiled executable, never the verdict. The private OS cache
// is outside the checkout so opening a project cannot supply a prebuilt sim.
struct SimulationCache {
  let directory: URL
  let signature: String

  init?(
    _ project: Project, bench: String, scratch: URL, tool: String, flags: [String], files: [URL]
  ) {
    guard let caches = fm.urls(for: .cachesDirectory, in: .userDomainMask).first else { return nil }
    var owner = SimulationDigest()
    owner.add(project.root.path)
    owner.add(bench)
    let root = caches.appendingPathComponent("org.gyr.code/fpga-sim")
    directory = root.appendingPathComponent(owner.value())
    var digest = SimulationDigest()
    digest.add("simulation-format-1")
    do {
      // OSS CAD Suite ships shell launchers in bin and binaries in libexec.
      for name in tool == "iverilog" ? ["iverilog", "vvp"] : ["verilator"] {
        let command = try executable(name)
        digest.add(command.path)
        try digest.add(file: command)
        let suite = command.deletingLastPathComponent().deletingLastPathComponent()
        for binary in name == "verilator" ? ["verilator_bin"] : [name, "ivl", "ivlpp"] {
          let url = suite.appendingPathComponent("libexec/\(binary)")
          if exists(url) { try digest.add(file: url) }
        }
      }
      for key in [
        "VERILATOR_ROOT", "VERILATOR_BIN", "IVERILOG_ICONFIG", "CXX", "CXXFLAGS", "SDKROOT",
        "MACOSX_DEPLOYMENT_TARGET",
      ] {
        digest.add(env[key] ?? "")
      }
      for (index, flag) in flags.enumerated() {
        // Make's parallelism changes between batch and single-bench runs.
        if index > 0 && flags[index - 1] == "-j" { continue }
        digest.add(flag.replacingOccurrences(of: scratch.path + "/", with: "$scratch/"))
      }
      var queue = files
      var known = Set<URL>()
      while let file = queue.popLast() {
        let key = file.path.replacingOccurrences(of: scratch.path + "/", with: "$scratch/")
        digest.add(key)
        if !known.insert(file).inserted { continue }
        guard known.count <= 4096,
          try file.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile == true
        else { return nil }
        let bytes = try Data(contentsOf: file, options: .mappedIfSafe)
        digest.add(bytes)
        guard let text = String(data: bytes, encoding: .utf8) else { return nil }
        for item in matches(#"\x60include\s*(?:"([^"]+)"|(\S+))"#, text) {
          // A macro-expanded or unresolved include has no reliable cache key.
          guard !item[1].isEmpty, !item[1].hasPrefix("/") else { return nil }
          let count = queue.count
          for dir in project.includes + [scratch, file.deletingLastPathComponent(), project.root] {
            let path = dir.appendingPathComponent(item[1]).standardizedFileURL
            if exists(path) { queue.append(path) }
          }
          if queue.count == count { return nil }
        }
      }
      signature = digest.value()
    } catch { return nil }
  }

  func restore(_ target: URL) -> Bool {
    let source = directory.appendingPathComponent("image")
    guard
      let fields = try? json(directory.appendingPathComponent("manifest.json"), max: 1024)
        as? [String: String],
      fields["inputs"] == signature, let checksum = fields["image"], !source.isSymlink,
      (try? SimulationDigest.checksum(source)) == checksum
    else { return false }
    do {
      try fm.createDirectory(
        at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
      try fm.copyItem(at: source, to: target)
      guard try SimulationDigest.checksum(target) == checksum else {
        try? fm.removeItem(at: target)
        return false
      }
      return true
    } catch { return false }
  }

  func save(_ image: URL) {
    guard !cancelled else { return }
    do {
      try fm.createDirectory(
        at: directory, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
      let target = directory.appendingPathComponent("image")
      let metadata = ["inputs": signature, "image": try SimulationDigest.checksum(image)]
      try Data(contentsOf: image, options: .mappedIfSafe).write(to: target, options: .atomic)
      try fm.setAttributes([.posixPermissions: 0o700], ofItemAtPath: target.path)
      try JSONEncoder().encode(metadata).write(
        to: directory.appendingPathComponent("manifest.json"), options: .atomic)
    } catch { record("L", "Could not update simulation cache · \(error.localizedDescription)") }
  }
}

struct SimulationCapture: Codable {
  let inputs: String
  let complete: Bool
  let starts: [String: UInt64]
  let trace: String?
  // Older manifests are still replayable. They cannot prove that the
  // currently selected simulator passed the bench.
  let simulator: String?

  static func url(_ project: Project, _ name: String) -> URL {
    project.output.appendingPathComponent(name + ".capture.json")
  }

  static func load(_ project: Project, _ name: String, matching inputs: String) -> Self? {
    let path = url(project, name)
    guard !path.isSymlink,
      let info = try? path.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey]),
      info.isRegularFile == true, let size = info.fileSize, size <= 1 << 20,
      let data = try? Data(contentsOf: path),
      let capture = try? JSONDecoder().decode(Self.self, from: data), capture.inputs == inputs
    else { return nil }
    return capture
  }
}

// Isolate benchmarks in worker processes. This keeps callbacks, staging,
// simulator output and Foundation.Process lifetimes local to each bench.
// Only the coordinator writes aggregate test history or wave.vcd.
private final class BenchWorker {
  let bench: TestBench
  let process = Process()
  let pipe = Pipe()
  var pending = Data()
  var terminal = false

  init(project: Project, bench: TestBench, target: String?) throws {
    self.bench = bench
    process.executableURL = URL(fileURLWithPath: CommandLine.arguments[0]).standardizedFileURL
    process.arguments = [
      "run-worker", project.root.path, project.source.path, target ?? bench.name,
    ]
    process.standardInput = FileHandle.nullDevice
    process.standardOutput = pipe.fileHandleForWriting
    process.standardError = pipe.fileHandleForWriting
    let fd = pipe.fileHandleForReading.fileDescriptor
    guard fcntl(fd, F_SETFL, O_NONBLOCK) == 0 else { throw Failure("Cannot open worker pipe") }
    try process.run()
    try? pipe.fileHandleForWriting.close()
  }

  func drain(_ onRecord: (TestBench, [String]) -> Void) -> Bool {
    var bytes = [UInt8](repeating: 0, count: 32768)
    let fd = pipe.fileHandleForReading.fileDescriptor
    var readAny = false
    for _ in 0..<8 {
      let count = Darwin.read(fd, &bytes, bytes.count)
      guard count > 0 else { break }
      readAny = true
      pending.append(contentsOf: bytes.prefix(count))
      while let end = pending.firstIndex(of: 10) {
        let line = String(decoding: pending.prefix(upTo: end), as: UTF8.self)
        pending.removeSubrange(...end)
        let fields = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
        if fields.count == 5 {
          if fields[0] == "T", fields[3] == bench.name, fields[2] != "RUN" { terminal = true }
          onRecord(bench, fields)
        } else {
          record("L", line, bench.name)
        }
      }
    }
    return readAny
  }
}

func simulateParallel(
  project: Project, requests: [(TestBench, String?)], jobs: Int,
  onRecord: (TestBench, [String]) -> Void
) throws -> Int {
  record("L", "Running up to \(jobs) independent benches in parallel")
  var next = 0
  var failures = 0
  var working = [BenchWorker]()
  var stopping: TimeInterval?
  defer {
    for worker in working where worker.process.isRunning { worker.process.terminate() }
    for worker in working { worker.process.waitUntilExit() }
  }
  while !working.isEmpty || (!cancelled && next < requests.count) {
    while !cancelled && working.count < jobs && next < requests.count {
      let (bench, target) = requests[next]
      next += 1
      do {
        working.append(try BenchWorker(project: project, bench: bench, target: target))
      } catch {
        failures += 1
        onRecord(bench, ["T", bench.name, "FAIL · launch", bench.name, "1"])
        record("L", error.localizedDescription, bench.name)
      }
    }
    if cancelled && stopping == nil {
      stopping = ProcessInfo.processInfo.systemUptime
      for worker in working where worker.process.isRunning { worker.process.terminate() }
    }
    var received = false
    for i in working.indices.reversed() {
      let worker = working[i]
      if worker.drain(onRecord) { received = true }
      if worker.process.isRunning {
        if let stopping, ProcessInfo.processInfo.systemUptime - stopping > 3 {
          kill(worker.process.processIdentifier, SIGKILL)
        }
        continue
      }
      while worker.drain(onRecord) {}
      worker.process.waitUntilExit()
      if worker.process.terminationStatus != 0 || !worker.terminal {
        failures += 1
        let name = worker.bench.name
        if !worker.terminal {
          onRecord(worker.bench, ["T", name, cancelled ? "STOPPED" : "FAIL", name, "1"])
        }
      }
      working.remove(at: i)
    }
    if received { fflush(stdout) } else if !working.isEmpty { usleep(10000) }
  }
  return failures
}
