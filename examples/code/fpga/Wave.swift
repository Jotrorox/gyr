import Foundation

// Aliases share one history. VCD writers can emit multiple delta cycles at
// one timestamp. Only the settled value should count as a transition.
private final class Track {
  let width: Int
  var history = ""
  var pending = ""
  var time: UInt64 = 0
  var previous = ""
  init(_ width: Int) { self.width = width }
  func flush() {
    if !pending.isEmpty && previous != pending {
      history.append("\(time)=\(pending) ")
      previous = pending
    }
  }
  func set(_ value: String, at tick: UInt64) {
    if tick != time { flush() }
    pending = value
    time = tick
  }
}

// VCD tokens are whitespace delimited. A directive may span lines and a
// single line can contain a timestamp followed by many changes.
private struct VCD {
  let bytes: [UInt8]
  var pos = 0
  mutating func next() -> String? {
    while pos < bytes.count && bytes[pos] <= 32 { pos += 1 }
    guard pos < bytes.count else { return nil }
    let start = pos
    while pos < bytes.count && bytes[pos] > 32 { pos += 1 }
    return String(decoding: bytes[start..<pos], as: UTF8.self)
  }
  mutating func fields() -> [String] {
    var parts = [String]()
    while let word = next(), word != "$end" {
      if parts.count < 6 { parts.append(word) }
    }
    return parts
  }
}

// The waveform viewer, coverage report and logic analyzer use the same
// settled values, aliases, timestamps and limits for a recording.
struct WaveRecording {
  let time: UInt64
  let unit: String
  let entries: [(name: String, width: Int, history: String)]
  let limited: Bool
}

func readWaveform(_ url: URL) throws -> WaveRecording {
  let fh = try FileHandle(forReadingFrom: url)
  defer { try? fh.close() }
  let limit = 16 << 20
  // Use the same budget while decoding and emitting. A full MinePGA
  // gameplay trace exceeds 8 MiB after expanding the one-hot indices
  // to eight-bit values, even though it fits in the editor's preview.
  let sampleLimit = 14 << 20
  let bytes = try fh.read(upToCount: limit + 1) ?? Data()
  var limited = bytes.count > limit
  let count = limited ? (bytes.prefix(limit).lastIndex { $0 <= 32 } ?? 0) : bytes.count
  var vcd = VCD(bytes: Array(bytes.prefix(count)))
  var entries: [(String, Track)] = []
  var tracks = [String: Track]()
  var scope = [String]()
  var time: UInt64 = 0
  var emitted = 0
  var unit = "ticks"
  while let token = vcd.next() {
    if cancelled { throw Failure("Cancelled") }
    switch token {
    case "$timescale":
      let scale = vcd.fields().joined()
      if !scale.isEmpty { unit = String(scale.prefix(32)) }
    case "$scope":
      let parts = vcd.fields()
      guard scope.count < 128 else { throw Failure("More than 128 nested VCD scopes") }
      if parts.count >= 2 { scope.append(String(parts[1].prefix(512))) }
    case "$upscope":
      _ = scope.popLast()
      _ = vcd.fields()
    case "$var":
      let parts = vcd.fields()
      guard parts.count >= 4, let width = Int(parts[1]), width > 0 else { continue }
      guard entries.count < 512, width <= 512 else {
        limited = true
        continue
      }
      let id = parts[2]
      var name = (scope + [parts[3]]).joined(separator: ".")
      if parts.count > 4 && !parts[4].contains(":") { name += parts[4] }
      guard name.utf8.count <= 512 else {
        limited = true
        continue
      }
      let track = tracks[id] ?? Track(width)
      tracks[id] = track
      entries.append((name, track))
    case "$dumpall", "$dumpon", "$dumpoff", "$dumpvars", "$end": break
    default:
      guard let c = token.first else { continue }
      if c == "$" {
        _ = vcd.fields()
      } else if c == "#" {
        guard let next = UInt64(token.dropFirst()), next >= time else {
          throw Failure("Invalid or decreasing VCD timestamp")
        }
        time = next
      } else if "01xXzZbBrR".contains(c) {
        let vector = "bBrR".contains(c)
        let id = vector ? vcd.next() : String(token.dropFirst())
        guard let id, let track = tracks[id] else { continue }
        var value = (vector ? String(token.dropFirst()) : String(c)).lowercased()
        if c == "r" || c == "R" {
          value = "r" + value
        } else {
          guard !value.isEmpty, value.utf8.count <= track.width,
            value.allSatisfy({ "01xz".contains($0) })
          else { continue }
          // Short vectors extend with zeroes or with their leading X/Z.
          let pad = value.first == "x" || value.first == "z" ? String(value.prefix(1)) : "0"
          value = String(repeating: pad, count: track.width - value.utf8.count) + value
        }
        emitted += String(time).utf8.count + value.utf8.count + 2
        if emitted > sampleLimit {
          limited = true
          break
        }
        track.set(value, at: time)
      }
    }
    if emitted > sampleLimit { break }
  }
  guard !entries.isEmpty else {
    throw Failure("No supported VCD signals in \(url.lastPathComponent)")
  }
  var rows = [(String, Int, String)]()
  var written = 0
  for (name, track) in entries {
    track.flush()
    written += track.history.utf8.count
    if written > sampleLimit {
      limited = true
      break
    }
    rows.append((name, track.width, track.history))
  }
  return WaveRecording(time: time, unit: unit, entries: rows, limited: limited)
}

func waveform(_ url: URL, original: URL? = nil) throws {
  let wave = try readWaveform(url)
  record("Z", String(wave.time), wave.unit, (original ?? url).path)
  for row in wave.entries { record("W", row.name, row.history) }
  if wave.limited { record("L", "Trace preview limited. Open the full recording in Surfer.") }
}

extension Project {
  func trace() throws -> URL {
    if ["vcd", "fst"].contains(source.pathExtension.lowercased()) { return source }
    if let configured = settings["wave"] as? String { return try local(configured) }
    return output.appendingPathComponent("wave.vcd")
  }
  func openSurfer(signal: String, cursor: String) throws {
    let file = try trace()
    guard exists(file) else { throw Failure("Simulate first or set wave in fpga.json") }
    try prepare()
    let child = Process()
    child.executableURL = try executable("surfer")
    child.currentDirectoryURL = output
    var args = [file.path]
    let state = output.appendingPathComponent("layout.surf.ron")
    if exists(state) { args += ["--state-file", state.path] }
    var commands = [String]()
    if signal.range(of: #"^[a-zA-Z0-9_.$\[\]]+$"#, options: .regularExpression) != nil {
      commands.append("variable_add " + signal)
    }
    if let time = UInt64(cursor) { commands.append("cursor_set \(time)") }
    if !commands.isEmpty {
      let path = output.appendingPathComponent("surfer.commands")
      try commands.joined(separator: "\n").write(to: path, atomically: true, encoding: .utf8)
      args += ["--command-file", path.path]
    }
    child.arguments = args
    child.standardInput = FileHandle.nullDevice
    child.standardOutput = FileHandle.nullDevice
    child.standardError = FileHandle.nullDevice
    try child.run()
    record("L", "Opened \(file.lastPathComponent) in Surfer")
  }
}
