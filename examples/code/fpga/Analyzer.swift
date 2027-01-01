import Darwin
import Foundation

// GYR1: 13 header bytes, little-endian packed samples, then the low byte
// of their sum (including header). A per-build tag guards against decoding
// a capture from a board still running a different probe configuration.
private struct CapturePlan: Codable {
  struct Probe: Codable {
    let name: String
    let bits: Int
    let shift: Int
  }
  let probes: [Probe]
  let depth: Int
  let pre: Int
  let trigger: Int
  let mode: String
  let match: UInt32
  let periodPS: Int
  let divider: Int
  let tag: UInt32
  var width: Int { probes.reduce(0) { $0 + $1.bits } }
  var stride: Int { (width + 7) / 8 }
  var ram: Int { ((width + 15) / 16) * ((depth + 1023) / 1024) }
  var header: [UInt8] {
    var bytes = Array("GYR1".utf8)
    for i in 0..<4 { bytes.append(UInt8(truncatingIfNeeded: tag >> (8 * i))) }
    bytes.append(UInt8(width))
    for value in [depth, pre] {
      bytes.append(UInt8(truncatingIfNeeded: value))
      bytes.append(UInt8(value >> 8))
    }
    return bytes
  }

  func validate() throws {
    guard !probes.isEmpty, probes.count <= 32, depth >= 16, depth <= 2048,
      depth.nonzeroBitCount == 1, (0..<depth).contains(pre), probes.indices.contains(trigger),
      (1...1_000_000_000).contains(periodPS), (4...65535).contains(divider),
      ["rise", "fall", "high", "low", "equal", "change"].contains(mode)
    else { throw Failure("Invalid analyzer configuration. Generate the capture design again.") }
    var cursor = 0
    for p in probes {
      guard (1...32).contains(p.bits), p.shift == cursor, cursor + p.bits <= 32,
        p.name.utf8.count <= 256, captureParts(p.name) != nil
      else {
        throw Failure("Select signals totaling at most 32 bits. Use bus slices to reduce width.")
      }
      cursor += p.bits
    }
    if mode == "equal" && (UInt64(match) >> probes[trigger].bits) != 0 {
      throw Failure("Trigger value does not fit the selected probe")
    }
  }

  // The recorder freezes the first qualifying window and retransmits it
  // until reset. Circular addressing is modulo DEPTH (a power of two).
  func rtl() -> String {
    let t = probes[trigger]
    let test: String
    switch mode {
    case "rise": test = "!previous[0] && watched[0]"
    case "fall": test = "previous[0] && !watched[0]"
    case "high": test = "watched[0]"
    case "low": test = "!watched[0]"
    case "change": test = "watched != previous"
    default: test = "watched == \(t.bits)'d\(match)"
    }
    let body = header.enumerated().map { "        \($0.offset): next_byte = 8'd\($0.element);" }
      .joined(separator: "\n")
    return """
      // Gyr Code debug UART, 115200 8N1. Reset the design to arm again.
      module gyr_analyzer #(
        parameter integer DIV = \(divider)
      ) (
        input wire clk, rst,
        input wire [\(width-1):0] probe,
        output wire tx
      );
        localparam integer DEPTH = \(depth);
        localparam integer PRE = \(pre);
        localparam integer POST = DEPTH - PRE - 1;
        localparam integer AW = $clog2(DEPTH);
        localparam integer W = \(width);
        localparam integer STRIDE = \(stride);
        localparam integer LAST = 13 + DEPTH * STRIDE;

        reg [W-1:0] sample = 0;
        reg valid = 0, seen = 0, frozen = 0;
        wire [\(t.bits-1):0] watched = sample[\(t.shift + t.bits - 1):\(t.shift)];
        reg [\(t.bits-1):0] previous = 0;
        reg [AW:0] filled = 0, remaining = 0;
        reg [AW-1:0] wr = 0, rd = 0;
        wire fire = filled >= PRE && (\(test));
        wire final_word = seen ? remaining == 1 : fire && POST == 0;
        (* ram_style = "block" *) reg [W-1:0] memory [0:DEPTH-1];
        reg [W-1:0] data;
        always @(posedge clk) begin
          if (!rst && valid && !frozen) memory[wr] <= sample;
          data <= memory[rd];
        end

        reg [15:0] divider = 0;
        reg [9:0] shift = 10'h3ff;
        reg [3:0] busy = 0;
        reg [13:0] index = 0;
        reg [1:0] lane = 0;
        reg [7:0] checksum = 0;
        wire [31:0] padded = {{(32-W){1'b0}}, data};
        reg [7:0] next_byte;
        always @* begin
          case (index)
      \(body)
            LAST: next_byte = checksum;
            default: next_byte = padded[lane*8 +: 8];
          endcase
        end
        assign tx = shift[0];

        always @(posedge clk) begin
          sample <= probe;
          valid <= 1;
          if (rst) begin
            wr <= 0; rd <= 0; filled <= 0; seen <= 0; frozen <= 0;
            previous <= 0; remaining <= 0; valid <= 0;
            shift <= 10'h3ff; busy <= 0; divider <= 0;
            index <= 0; lane <= 0; checksum <= 0;
          end else if (!frozen) begin
            if (valid) begin
              previous <= watched;
              if (filled < DEPTH) filled <= filled + 1'b1;
              wr <= wr + 1'b1;
              if (final_word) begin
                frozen <= 1;
                rd <= wr + 1'b1;
              end else if (seen) remaining <= remaining - 1'b1;
              else if (fire) begin
                seen <= 1;
                remaining <= POST;
              end
            end
          end else if (divider != 0) divider <= divider - 1'b1;
          else begin
            divider <= DIV - 1;
            if (busy != 0) begin
              shift <= {1'b1, shift[9:1]};
              busy <= busy - 1'b1;
            end else begin
              shift <= {1'b1, next_byte, 1'b0};
              busy <= 9;
              if (index == LAST) begin
                index <= 0;
                checksum <= 0;
              end else begin
                index <= index + 1'b1;
                checksum <= checksum + next_byte;
                if (index >= 13) begin
                  if (lane == STRIDE - 1) begin
                    lane <= 0;
                    rd <= rd + 1'b1;
                  end else lane <= lane + 1'b1;
                end
              end
            end
          end
        end
      endmodule
      """
  }
}

private struct CaptureWire {
  let name: String
  let width: Int
  let direction: String
  let source: String
  let line: Int
}

// Restrict HDL and script interpolation to names resolved from the
// elaborated design and literal indices. No user expressions in Yosys.
private func captureParts(_ name: String) -> (String, Int?, Int?)? {
  guard
    let parts = matches(
      #"^([a-zA-Z_]\w*(?:\.[a-zA-Z_]\w*)*)(?:\[([0-9]{1,6})(?::([0-9]{1,6}))?\])?\z"#, name
    ).first
  else { return nil }
  let high = Int(parts[2])
  return (parts[1], high, Int(parts[3]) ?? high)
}

private struct CaptureDesign {
  let project: Project
  let dir: URL
  let clk: String
  let reset: String
  let tx: String
  let config: Object
  var nets = [String: CaptureWire]()
  var ports = [CaptureWire]()

  init(_ project: Project, _ dir: URL) throws {
    self.project = project
    self.dir = dir
    config = project.settings["analyzer"] as? Object ?? [:]
    clk = config["clock"] as? String ?? "clk"
    tx = config["tx"] as? String ?? "TXD"
    reset = config["reset"] as? String ?? (project.isMinePGA ? "rst" : "")
  }

  // Flatten once so that hierarchical names are resolved by synthesis,
  // including generate blocks and instance-dependent parameter values.
  mutating func scan() throws {
    guard project.top.isIdentifier, !project.files.isEmpty else {
      throw Failure("Choose a design top")
    }
    func quoted(_ file: URL) throws -> String {
      let path = file.path == project.root.path ? "." : project.relative(file)
      guard !path.hasPrefix("/"), !path.hasPrefix("-"),
        !path.contains(where: {
          "\"\\$;#*?{}".contains($0) || $0.isNewline || $0.asciiValue == 0
        })
      else { throw Failure("Unsupported synthesis path") }
      return "\"\(path)\""
    }
    let dirs = try project.includes.map { "-I " + (try quoted($0)) }
    let sources = try project.files.map(quoted)
    let inputs = (dirs + project.defines.map { "-D" + $0 } + sources).joined(separator: " ")
    let filename = dir.appendingPathComponent("design.il")
    let script =
      "read_verilog -sv \(inputs); hierarchy -check -top \(project.top); proc; flatten; write_rtlil \(try quoted(filename))"
    _ = try run("yosys", ["-q", "-p", script], cwd: project.root, seconds: 300)
    guard try filename.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0 <= 192 << 20 else {
      throw Failure("Analyzer design exceeds 192 MiB")
    }
    let il = try String(contentsOf: filename, encoding: .utf8)
    var inside = false
    var source = ""
    var line = 1
    for row in il.split(separator: "\n") {
      if row.hasPrefix("module ") {
        inside = row == "module \\" + project.top
        continue
      }
      if !inside { continue }
      if row.hasPrefix("  attribute \\src \"") {
        source = String(row.dropFirst(18).prefix { $0 != ":" })
        line = Int(row.dropFirst(19 + source.count).prefix(while: { $0.isNumber })) ?? 1
        continue
      }
      if !row.hasPrefix("  wire ") { continue }
      let fields = row.split(separator: " ")
      guard let last = fields.last, last.first == "\\" else { continue }
      let name = String(last.dropFirst())
      let size = fields.firstIndex(of: "width").flatMap { Int(fields[$0 + 1]) } ?? 1
      let dir = fields.first { ["input", "inout", "output"].contains($0) }.map(String.init) ?? ""
      let path = (try? project.local(source))?.path ?? ""
      let wire = CaptureWire(name: name, width: size, direction: dir, source: path, line: line)
      if !dir.isEmpty {
        guard name.isIdentifier, size > 0 else { throw Failure("Unsupported top port \(name)") }
        ports.append(wire)
      }
      if size > 0 && name.utf8.count <= 256 && captureParts(name)?.0 == name { nets[name] = wire }
      if nets.count > 32768 { throw Failure("Analyzer supports up to 32768 named nets") }
    }
    guard !nets.isEmpty else { throw Failure("No synthesized signals found under \(project.top)") }
  }

  func probes(
    _ selection: String, _ depth: String, _ pre: String, _ mode: String, _ index: String,
    _ match: String
  ) throws -> CapturePlan {
    let names = selection.split(separator: ",", omittingEmptySubsequences: false).map {
      $0.trimmingCharacters(in: .whitespaces)
    }
    guard names.count <= 32, Set(names).count == names.count else {
      throw Failure("Choose up to 32 different probes")
    }
    var signals = [CapturePlan.Probe]()
    var shift = 0
    for name in names {
      guard let (key, high, low) = captureParts(name), let signal = nets[key], key != tx,
        high ?? 0 < signal.width, high ?? 0 >= low ?? 0
      else { throw Failure("Unknown or invalid probe \(name). Scan signals first.") }
      let bits = high.map { $0 - (low ?? 0) + 1 } ?? signal.width
      signals.append(.init(name: name, bits: bits, shift: shift))
      shift += bits
    }
    let clockMHz =
      project.settings["frequencyMHz"] as? Double ?? Double(project.board?.frequency ?? 50)
    guard clockMHz.isFinite, (1...500).contains(clockMHz), let depth = Int(depth),
      let pre = Int(pre),
      let index = Int(index),
      let value = match.lowercased().hasPrefix("0x")
        ? UInt32(match.dropFirst(2), radix: 16) : UInt32(match)
    else {
      throw Failure("Check the clock frequency, depth, trigger and number of pre-trigger samples")
    }
    let plan = CapturePlan(
      probes: signals, depth: depth, pre: pre, trigger: index, mode: mode, match: value,
      periodPS: Int((1_000_000 / clockMHz).rounded()),
      divider: Int((clockMHz * 1_000_000 / 115200).rounded()), tag: .random(in: 1...UInt32.max))
    try plan.validate()
    let budget = try budget()
    guard plan.ram <= budget else {
      throw Failure(
        "Capture needs up to \(plan.ram) BSRAM blocks. \(budget) available. Reduce depth or probe width."
      )
    }
    return plan
  }

  func budget() throws -> Int {
    let summary =
      (try? json(project.output.appendingPathComponent("timing-summary.json"), max: 1 << 20))
      as? Object
    let current =
      summary?["board"] as? String == project.board?.name
      && summary?["top"] as? String == project.top
    let used = current ? summary?["routed:BSRAM"] as? Int : nil
    let ceiling = config["maxBRAM"] as? Int ?? 4
    guard (0...56).contains(ceiling), (0...56).contains(used ?? 0) else {
      throw Failure("Invalid BSRAM budget")
    }
    return min(ceiling, 56 - (used ?? (project.isMinePGA ? 52 : 0)))
  }

  func generate(_ plan: CapturePlan, route: Bool) throws {
    guard nets[clk]?.width == 1, nets[clk]?.direction == "input", nets[tx]?.direction == "output",
      nets[tx]?.width == 1, reset.isEmpty || nets[reset]?.width == 1 && reset != tx,
      project.top != "gyr_dut", project.top != "gyr_analyzer"
    else {
      throw Failure(
        "Set analyzer.clock, analyzer.tx and optionally analyzer.reset to single-bit signals in fpga.json"
      )
    }
    // Move the existing design behind a wrapper. Tap the named internal nets
    // without modifying the project or changing output drivers in-place.
    var script = "read_rtlil design.il\ncd \(project.top)\n"
    let declarations = ports.map { wire in
      "\(wire.direction) wire " + (wire.width == 1 ? "" : "[\(wire.width - 1):0] ") + wire.name
    }
    var bindings = ports.filter { $0.name != tx }.map { ".\($0.name)(\($0.name))" }
    var taps = [String: String]()
    var wires = ""
    var packed = [String]()
    for name in plan.probes.map(\.name) + (reset.isEmpty ? [] : [reset]) {
      guard let (key, _, _) = captureParts(name), let signal = nets[key] else {
        throw Failure("Invalid probe")
      }
      if taps[key] == nil {
        let wire = "gyr_tap_\(taps.count)"
        guard nets[wire] == nil else {
          throw Failure("Reserved analyzer net \(wire) is already present")
        }
        taps[key] = wire
        script += "add -output \(wire) \(signal.width)\nconnect -nomap -set \(wire) \(key)\n"
        wires += "wire [\(signal.width-1):0] \(wire);\n"
        bindings.append(".\(wire)(\(wire))")
      }
      if packed.count < plan.probes.count {
        packed.append((taps[key] ?? "") + name.dropFirst(key.count))
      }
    }
    script += """
      cd ..
      rename \(project.top) gyr_dut
      setattr -mod -unset top gyr_dut
      read_verilog -sv gyr_analyzer.sv wrapper.sv
      hierarchy -check -top \(project.top)
      proc
      check -assert
      """
    let wrapper = """
      module \(project.top)(\(declarations.joined(separator:",\n    ")));
      \(wires)
      gyr_dut dut(\(bindings.joined(separator:",\n    ")));
      gyr_analyzer capture(.clk(\(clk)), .rst(\(taps[reset] ?? "1'b0")),
        .probe({\(packed.reversed().joined(separator:", "))}), .tx(\(tx)));
      endmodule
      """
    for (file, content) in [
      ("gyr_analyzer.sv", plan.rtl()), ("wrapper.sv", wrapper), ("instrument.ys", script + "\n"),
    ] {
      try content.write(to: dir.appendingPathComponent(file), atomically: true, encoding: .utf8)
    }
    var commands = "script instrument.ys"
    if route {
      guard project.board?.gowin == true else {
        throw Failure("Choose Tang Primer 25K to build an analyzer bitstream")
      }
      commands += "; synth_gowin -family gw5a -top \(project.top) -json debug.json"
    }
    _ = try run("yosys", ["-q", "-p", commands], cwd: dir, seconds: 900)
    if !route { return }
    guard let cst = project.constraint, cst.pathExtension.lowercased() == "cst" else {
      throw Failure("Assign Tang Primer pins before building debug hardware")
    }
    let constraints = try String(contentsOf: cst, encoding: .utf8).replacingOccurrences(
      of: #"(?m)^([ \t]*IO_LOC\s+"[^"\r\n]+"\s+)"(\w+)"(?=\s*;)"#, with: "$1$2",
      options: .regularExpression)
    try constraints.write(
      to: dir.appendingPathComponent("pins.cst"), atomically: true, encoding: .utf8)
    let mhz = project.settings["frequencyMHz"] as? Double ?? 50
    _ = try run(
      "nextpnr-himbaechel",
      [
        "--device", Profile.primer.chip, "--vopt", "family=GW5A-25A",
        "--vopt", "cst=pins.cst", "--freq", String(mhz), "--json", "debug.json", "--report",
        "report.json",
        "--write", "routed.json", "--seed", String(project.settings["routingSeed"] as? Int ?? 1),
      ], cwd: dir, seconds: 900)
    guard let report = try json(dir.appendingPathComponent("report.json")) as? Object,
      let util = report["utilization"] as? [String: Object],
      let used = util["BSRAM"]?["used"] as? Int, used <= 56
    else { throw Failure("Could not verify post-route BSRAM use") }
    record("L", "Instrumented design occupies \(used) / 56 BSRAM sites")
    let mspi = project.isMinePGA || project.settings["mspiAsGPIO"] as? Bool == true
    _ = try run(
      "gowin_pack",
      (mspi ? ["--mspi_as_gpio"] : []) + ["-d", "GW5A-25A", "-o", "analyzer.fs", "routed.json"],
      cwd: dir)
    for name in ["debug.json", "routed.json"] {
      try? fm.removeItem(at: dir.appendingPathComponent(name))
    }
  }
}

extension CapturePlan {
  fileprivate func decode(_ stream: Data) -> Data? {
    guard stream.count >= header.count + stride * depth + 1 else { return nil }
    let key = Data(header)
    var start = stream.startIndex
    while let range = stream.range(of: key, in: start..<stream.endIndex) {
      let end = range.upperBound + stride * depth
      guard end < stream.endIndex else { return nil }
      if stream[range.lowerBound..<end].reduce(0, &+) == stream[end] {
        return Data(stream[range.lowerBound...end])
      }
      start = range.upperBound
    }
    return nil
  }

  fileprivate func acquire(_ source: String) throws -> Data {
    if !source.hasPrefix("/dev/") {
      let file = URL(fileURLWithPath: source)
      let info = try file.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey])
      guard info.isRegularFile == true, info.fileSize ?? 0 <= 8 << 20,
        let frame = decode(try Data(contentsOf: file))
      else { throw Failure("Need a complete GYR1 frame from this analyzer build (at most 8 MiB)") }
      return frame
    }
    guard source.range(of: #"^/dev/(cu\.[^/]+|ttys[0-9]+)\z"#, options: .regularExpression) != nil
    else { throw Failure("Select a serial callout device") }
    let fd = open(source, O_RDWR | O_NOCTTY | O_NONBLOCK)
    guard fd >= 0 else { throw Failure("Cannot open \(source)") }
    defer { close(fd) }
    var original = termios()
    guard tcgetattr(fd, &original) == 0 else { throw Failure("Select a UART device") }
    var port = original
    cfmakeraw(&port)
    port.c_cflag = tcflag_t(CS8 | CLOCAL | CREAD)
    guard cfsetspeed(&port, 115200) == 0, tcsetattr(fd, TCSANOW, &port) == 0 else {
      throw Failure("Cannot configure the UART at 115200 baud")
    }
    defer { tcsetattr(fd, TCSANOW, &original) }
    let deadline = ProcessInfo.processInfo.systemUptime + 60
    var buffer = [UInt8](repeating: 0, count: 4096)
    var stream = Data()
    record("L", "Listening at 115200 baud for the matching analyzer frame. Stop to cancel.")
    fflush(stdout)
    while !cancelled && ProcessInfo.processInfo.systemUptime < deadline {
      var peer = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
      let status = poll(&peer, 1, 100)
      if status == 0 || (status < 0 && errno == EINTR) { continue }
      guard status > 0, peer.revents & Int16(POLLIN) != 0 else {
        throw Failure("UART disconnected")
      }
      let n = Darwin.read(fd, &buffer, buffer.count)
      if n < 0 && (errno == EAGAIN || errno == EINTR) { continue }
      guard n > 0 else { throw Failure("UART read failed") }
      stream.append(contentsOf: buffer.prefix(n))
      if let frame = decode(stream) { return frame }
      if stream.count > 32768 { stream = Data(stream.suffix(16384)) }
    }
    throw Failure(
      cancelled
        ? "Stopped" : "No matching frame in 60 s. Check the debug image, trigger and baud rate.")
  }

  fileprivate func unpack(_ frame: Data) -> [[String]] {
    var values = [[String]](repeating: [], count: probes.count)
    let offset = header.count
    for sample in 0..<depth {
      var packed: UInt32 = 0
      for b in 0..<stride { packed |= UInt32(frame[offset + sample * stride + b]) << (8 * b) }
      for (i, p) in probes.enumerated() {
        let binary = String(packed >> p.shift, radix: 2)
        values[i].append(
          String(repeating: "0", count: max(0, p.bits - binary.count)) + binary.suffix(p.bits))
      }
    }
    return values
  }

  fileprivate func reference(_ simulation: URL, tick: String) throws -> [[String]] {
    let vcd = try readWaveform(simulation)
    let scale = vcd.unit.lowercased()
    let number = scale.prefix(while: { $0.isNumber })
    guard
      let factor = ["fs": 0.001, "ps": 1.0, "ns": 1000.0, "us": 1e6, "ms": 1e9, "s": 1e12][
        String(scale.dropFirst(number.count))],
      let units = Double(number), units > 0, units.isFinite
    else { throw Failure("VCD needs a valid timescale") }
    let period = Double(periodPS) / (units * factor)
    guard period >= 1 else {
      throw Failure("Simulation timestamps are coarser than the hardware clock")
    }
    var tracks = [[(UInt64, String)]]()
    for p in probes {
      guard let (key, high, low) = captureParts(p.name) else {
        throw Failure("Invalid capture probe")
      }
      // A focused testbench can start below top, e.g. tb.dut.u_play
      // instead of top.u_net.u_mc.u_play. Keep at least the last instance
      // and the net, and reject ambiguous paths rather than guessing.
      var suffix = key[...]
      var matches = vcd.entries.filter { item in item.name == key || item.name.hasSuffix("." + key)
      }
      while matches.isEmpty, let dot = suffix.firstIndex(of: ".") {
        suffix = suffix[suffix.index(after: dot)...]
        if !suffix.contains(".") { break }
        matches = vcd.entries.filter { $0.name.hasSuffix("." + suffix) }
      }
      guard matches.count == 1, let track = matches.first, high ?? 0 < track.width,
        high != nil || track.width == p.bits
      else {
        throw Failure(
          "Need one matching \(key) of the same width in the simulation. Check $dumpvars.")
      }
      let samples: [(UInt64, String)] = track.history.split(separator: " ").compactMap { change in
        let pair = change.split(separator: "=")
        guard pair.count == 2, let time = UInt64(pair[0]), pair[1].count == track.width else {
          return nil
        }
        return (time, String(pair[1].dropLast(low ?? 0).suffix(p.bits)))
      }
      tracks.append(samples)
    }
    var anchor = UInt64(tick)
    if tick.isEmpty {
      var before: UInt32?
      let trace = tracks[trigger]
      let earliest = UInt64((Double(pre) * period).rounded())
      for (i, sample) in trace.enumerated() {
        let (stamp, bits) = sample
        guard let value = UInt32(bits, radix: 2) else {
          before = nil
          continue
        }
        let hit: Bool
        switch mode {
        case "rise": hit = value & 1 == 1 && (before ?? 0) & 1 == 0
        case "fall": hit = value & 1 == 0 && (before ?? 0) & 1 == 1
        case "high": hit = value & 1 == 1
        case "low": hit = value & 1 == 0
        case "change": hit = (before ?? 0) != value
        default: hit = value == match
        }
        if hit && stamp >= earliest {
          anchor = stamp
          break
        }
        // A level already asserted while the ring fills can still fire
        // on the first armed cycle. An early edge cannot.
        if hit && ["high", "low", "equal"].contains(mode)
          && (i + 1 == trace.count || trace[i + 1].0 > earliest)
        {
          anchor = earliest
          break
        }
        before = value
      }
    }
    guard let anchor, anchor <= vcd.time else {
      throw Failure("No matching trigger in the trace. Enter its time in simulation ticks.")
    }
    var sampled = [[String]]()
    for (probe, track) in zip(probes, tracks) {
      var samples = [String]()
      var position = 0
      for i in 0..<depth {
        let t = (Double(anchor) + Double(i - pre) * period).rounded()
        guard t >= 0, t < Double(UInt64.max), UInt64(t) <= vcd.time else {
          throw Failure(
            "Simulation does not cover the trigger window. Check its time or extend the recording.")
        }
        while position < track.count && track[position].0 <= UInt64(t) { position += 1 }
        samples.append(
          position == 0 ? String(repeating: "x", count: probe.bits) : track[position - 1].1)
      }
      sampled.append(samples)
    }
    record("L", "Aligned capture at simulation tick \(anchor) (\(vcd.unit))")
    return sampled
  }

  fileprivate func export(_ frame: Data, to dir: URL, compare: URL?, tick: String) throws {
    let data = unpack(frame)
    let reference = try compare.map { try self.reference($0, tick: tick) }
    let file = dir.appendingPathComponent(compare == nil ? "capture.vcd" : "compare.vcd")
    var vcd = "$timescale 1ps $end\n$scope module analyzer $end\n$var wire 1 T trigger $end\n"
    if reference != nil { vcd += "$var wire 1 M mismatch $end\n" }
    for (i, p) in probes.enumerated() {
      vcd += "$var wire \(p.bits) a\(i) \(p.name) $end\n"
      if reference != nil { vcd += "$var wire \(p.bits) s\(i) sim.\(p.name) $end\n" }
    }
    vcd += "$upscope $end\n$enddefinitions $end\n"
    var mismatches = 0
    var unknown = 0
    var first: Int?
    for i in 0..<depth {
      vcd += "#\(i*periodPS)\n\(i==pre ? 1:0)T\n"
      var bad = false
      var missing = false
      for p in probes.indices {
        let actual = data[p][i]
        vcd += "b\(actual) a\(p)\n"
        if let expected = reference?[p][i] {
          vcd += "b\(expected) s\(p)\n"
          if !expected.allSatisfy({ $0 == "1" || $0 == "0" }) {
            missing = true
          } else if expected != actual {
            bad = true
          }
        }
      }
      if bad {
        mismatches += 1
        if first == nil { first = i }
      }
      if missing { unknown += 1 }
      if reference != nil { vcd += bad ? "1M\n" : missing ? "xM\n" : "0M\n" }
    }
    try vcd.write(to: file, atomically: true, encoding: .utf8)
    try waveform(file)
    let detail =
      reference == nil
      ? "\(width) bits · \(depth) samples · trigger at \(pre) · \(periodPS) ps/clock"
      : "\(mismatches) differing cycle\(mismatches == 1 ? "" : "s") · \(unknown) with X/Z · \(depth) compared"
    record("o", detail, String((first ?? pre) * periodPS), file.path)
  }
}

extension Project {
  func analyzer(_ action: String, arguments: [String]) throws {
    func field(_ i: Int, _ fallback: String = "") -> String {
      arguments.indices.contains(i) ? arguments[i] : fallback
    }
    try prepare()
    let base = try local(".gyr/fpga/analyzer")
    guard !base.isSymlink else { throw Failure("Linked analyzer output") }
    try fm.createDirectory(at: base, withIntermediateDirectories: true)
    let manifest = base.appendingPathComponent("plan.json")
    let capture = base.appendingPathComponent("capture.bin")
    if action == "capture-read" || action == "capture-compare" {
      guard !manifest.isSymlink, exists(manifest),
        (try manifest.resourceValues(forKeys: [.fileSizeKey])).fileSize ?? 0 <= 65536
      else {
        throw Failure("Generate the matching analyzer design first")
      }
      let plan = try JSONDecoder().decode(CapturePlan.self, from: Data(contentsOf: manifest))
      try plan.validate()
      let comparing = action == "capture-compare"
      let source = comparing || field(0).isEmpty ? capture.path : field(0)
      guard !capture.isSymlink else { throw Failure("Linked analyzer capture") }
      let frame = try plan.acquire(source)
      if !comparing { try frame.write(to: capture, options: .atomic) }
      let simulation =
        comparing
        ? (field(0).isEmpty
          ? output.appendingPathComponent("wave.vcd") : URL(fileURLWithPath: field(0))) : nil
      try plan.export(frame, to: base, compare: simulation, tick: field(1))
      return
    }
    let dir = base.appendingPathComponent(UUID().uuidString, isDirectory: true)
    try fm.createDirectory(at: dir, withIntermediateDirectories: false)
    var published = false
    defer { if !published { try? fm.removeItem(at: dir) } }
    var design = try CaptureDesign(configured(for: .synthesis), dir)
    try design.scan()
    if action == "analyzer" {
      let signals = design.nets.keys.sorted()
      let budget = try design.budget()
      record(
        "i", "\(signals.count) nets · \(budget) BSRAM budget · \(design.clk) → \(design.tx)",
        isMinePGA ? "save_err,fl_start,fl_ready,fl_op,blk_count" : "")
      for device in try fm.contentsOfDirectory(atPath: "/dev").sorted()
      where device.hasPrefix("cu.") {
        record("u", "/dev/" + device)
      }
      for name in signals where name != design.tx {
        if let n = design.nets[name] { record("a", name, String(n.width), n.source, n.line) }
      }
      return
    }
    guard action == "capture-build", ["rtl", "build"].contains(field(6, "rtl")) else {
      throw Failure("Choose RTL or a Tang build")
    }
    let plan = try design.probes(
      field(0), field(1, "256"), field(2, "64"), field(3, "rise"), field(4, "0"), field(5, "1"))
    let route = field(6) == "build"
    try design.generate(plan, route: route)
    let encoded = try JSONEncoder().encode(plan)
    try encoded.write(to: dir.appendingPathComponent("plan.json"), options: .atomic)
    try encoded.write(to: manifest, options: .atomic)
    published = true
    let dest = dir.appendingPathComponent(route ? "analyzer.fs" : "gyr_analyzer.sv")
    record(
      "o",
      "\(dest.lastPathComponent) · \(plan.width) bits × \(plan.depth) · ≤\(plan.ram) BSRAM · \(design.tx) at 115200 baud",
      "", dest.path)
  }
}
