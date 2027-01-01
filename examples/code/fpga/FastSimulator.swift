import Foundation

// Verilator currently promotes shortreal to binary64. The server bench
// checks the four expected bytes of a health packet with $shortrealtobits.
// Adapt only this exact idiom on the instrumented copy. Keep the compare,
// stimulus, expected health and design under test as written.
private enum HealthPacket {
  static let original = """
    task automatic exp_health(input int h);
            shortreal f;
            logic [31:0] fb;
            begin
                f  = h;
                fb = $shortrealtobits(f);
    """
  static let replacement = """
    import "DPI-C" function int unsigned gyr_health_bits(input real h); task automatic exp_health(input int h);
            real f;
            logic [31:0] fb;
            begin
                f  = h;
                fb = gyr_health_bits(f);
    """
  static let helper = """
    #include <cstdint>
    #include <cstring>
    #include <limits>
    extern "C" uint32_t gyr_health_bits(double value) {
        static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4);
        const float binary32 = static_cast<float>(value);
        uint32_t bits;
        std::memcpy(&bits, &binary32, sizeof bits);
        return bits;
    }

    """
}

extension Project {
  // Select a backend before instrumentation so the cache and the simulator
  // agree on the language and scheduling semantics used for this run.
  func fastSimulation(bench: TestBench) throws -> Bool {
    let local = (settings["testOptions"] as? [String: Object])?[bench.name] ?? [:]
    var config = self
    config.settings.merge(local) { _, override in override }
    let enabled = try config.diagnosticOption("fastSimulation", default: false)
    if let choice = local["simulator"] {
      guard let name = choice as? String, ["iverilog", "verilator"].contains(name) else {
        throw Failure("Choose iverilog or verilator for \(bench.name)")
      }
      if name == "iverilog" { return false }
    }
    guard enabled || config.settings["simulator"] as? String == "verilator" else { return false }
    if isMinePGA {
      switch bench.name {
      case "tb_mc_worldgen", "tb_spi_flash", "tb_top", "tb_uart_status", "tb_w5500_net",
        "tb_w5500_spi":
        break
      case "tb_mc_server":
        let source = read(bench.file)
        guard source.contains(HealthPacket.original),
          source.components(separatedBy: "$shortrealtobits").count == 2
        else {
          record("L", "tb_mc_server · Using Icarus for a modified health packet check")
          return false
        }
      default:
        record("L", "\(bench.name) · Using Icarus for an unrecognized MinePGA bench")
        return false
      }
    }
    if enabled && (try? executable("verilator")) == nil {
      record("L", "\(bench.name) · Verilator unavailable, using Icarus")
      return false
    }
    return true
  }

  func verilatorPlan(bench: TestBench, testFiles: [URL], scratch: URL, plusargs: [String]) throws
    -> (files: [URL], compileArgs: [String], plusargs: [String])
  {
    let local = (settings["testOptions"] as? [String: Object])?[bench.name] ?? [:]
    var config = self
    config.settings.merge(local) { _, override in override }
    let prefix = "+verilator+seed+"
    let seeds = plusargs.filter { $0.hasPrefix(prefix) }
    let option = config.settings["simulationSeed"]
    let seed: Int
    if let option {
      guard let value = option as? NSNumber, CFGetTypeID(value) != CFBooleanGetTypeID(),
        let integer = option as? Int, seeds.isEmpty
      else { throw Failure("Set simulationSeed to an integer and omit +verilator+seed+") }
      seed = integer
    } else if let argument = seeds.first {
      guard seeds.count == 1, let integer = Int(argument.dropFirst(prefix.count)) else {
        throw Failure("Use one numeric +verilator+seed+ argument")
      }
      seed = integer
    } else {
      seed = 1
    }
    guard (1...Int(Int32.max)).contains(seed) else {
      throw Failure("simulationSeed must be between 1 and 2147483647")
    }
    var compile = [String]()
    var units = testFiles
    if isMinePGA {
      // Keep width and initialization diagnostics visible without promoting
      // known project warnings to fatal compiler errors.
      compile.append("-Wno-fatal")
      if !read(bench.file).contains("$dumpfile(") { compile.append("--no-trace") }
      if bench.name == "tb_mc_server" {
        guard testFiles.count == 1, let file = testFiles.first,
          file.path == scratch.appendingPathComponent(bench.file.lastPathComponent).path,
          !file.isSymlink
        else { throw Failure("Expected a private copy of tb_mc_server") }
        let body = try String(contentsOf: file, encoding: .utf8)
        guard body.contains(HealthPacket.original) else {
          throw Failure("The health check changed during compilation. Run again with Icarus.")
        }
        try body.replacingOccurrences(of: HealthPacket.original, with: HealthPacket.replacement)
          .write(to: file, atomically: true, encoding: .utf8)
        let helper = scratch.appendingPathComponent("gyr_health.cpp")
        try HealthPacket.helper.write(to: helper, atomically: true, encoding: .utf8)
        units.append(helper)
        record("L", "tb_mc_server · IEEE binary32 DPI conversion for $shortrealtobits")
      }
    }
    if try config.diagnosticOption("coverageEnabled", default: false) {
      compile.append("--coverage")
    }
    record("L", "\(bench.name) · Verilator · seed \(seed) · two-state simulation")
    return (units, compile, plusargs.filter { !$0.hasPrefix(prefix) } + [prefix + String(seed)])
  }
}

extension TestBench {
  // Verilator dumps the entire model for $dumpvars, even when passed a
  // short list of probes. Capture just the same signals as the Icarus
  // bench, including its initial clock sample and its 1 ps timescale.
  func fastTrace(signals: String) throws -> String {
    var seen = Set<String>()
    let probes = signals.split(separator: ",").map {
      $0.trimmingCharacters(in: .whitespaces)
    }.filter { seen.insert($0).inserted }
    guard !probes.isEmpty, probes.count <= 512,
      probes.allSatisfy({ $0.components(separatedBy: ".").allSatisfy(\.isIdentifier) })
    else { throw Failure("Expected up to 512 hierarchical Verilator probe names") }
    var header = ""
    var samples = ""
    var monitors = ""
    for (index, signal) in probes.enumerated() {
      let parts = signal.components(separatedBy: ".")
      for scope in parts.dropLast() {
        header += "  $fdisplay(gyr_vcd, \"$scope module \(scope) $end\");\n"
      }
      let leaf = parts.last ?? signal
      header +=
        "  $fdisplay(gyr_vcd, \"$var wire %0d p\(index) \(leaf) $end\", $bits(\(signal)));\n"
      for _ in parts.dropLast() {
        header += "  $fdisplay(gyr_vcd, \"$upscope $end\");\n"
      }
      let sample = """
        if ($bits(\(signal)) == 1) begin
          $fdisplay(gyr_vcd, "%bp\(index)", \(signal));
        end else begin
          $fdisplay(gyr_vcd, "b%0b p\(index)", \(signal));
        end

        """
      samples += sample
      monitors += """
        always @(\(signal)) begin
          if (gyr_vcd != 0) begin
            $fdisplay(gyr_vcd, "#%0d", longint'($realtime * 1000.0));
            \(sample)
            gyr_samples = gyr_samples + 1;
            if ((gyr_samples % 1024 == 0) && ($ftell(gyr_vcd) >= 15000000)) begin
              $fclose(gyr_vcd);
              gyr_vcd = 0;
              $display("Gyr waveform limited to 15 MB");
            end
          end
        end

        """
    }
    return """
      integer gyr_vcd = 0;
      integer gyr_samples = 0;
      initial begin
        gyr_vcd = $fopen("gyr.vcd", "w");
        if (gyr_vcd == 0) $fatal(1, "Cannot create gyr.vcd");
        $fdisplay(gyr_vcd, "$timescale 1ps $end");
        $fdisplay(gyr_vcd, "$scope module \(name) $end");
        \(header)
        $fdisplay(gyr_vcd, "$upscope $end");
        $fdisplay(gyr_vcd, "$enddefinitions $end");
        $fdisplay(gyr_vcd, "#0");
        $fdisplay(gyr_vcd, "$dumpvars");
        \(samples)
        $fdisplay(gyr_vcd, "$end");
        #1000 gyr_record_clock = 0;
      end
      \(monitors)
      final begin
        if (gyr_vcd != 0) begin
          $fdisplay(gyr_vcd, "#%0d", longint'($realtime * 1000.0));
          $fclose(gyr_vcd);
        end
      end
      """
  }
}
