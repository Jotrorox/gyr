import Foundation

struct TestScenario {
  let key: String
  let title: String
  let line: Int
}

struct TestBench {
  let name: String
  let file: URL
  let scenarios: [TestScenario]

  init(_ name: String, _ file: URL, mine: Bool) {
    self.name = name
    self.file = file
    var items = [TestScenario]()
    if mine && (name == "tb_mc_server" || name == "tb_mc_worldgen") {
      let milestones = name == "tb_mc_server" ? Self.server : Self.world
      let lines = read(file).components(separatedBy: "\n")
      var next = 0
      for (i, line) in lines.enumerated() where next < milestones.count {
        let (tag, id, label) = milestones[next]
        guard line.trimmingCharacters(in: .whitespaces).hasPrefix(tag) else { continue }
        items.append(TestScenario(key: name + "/" + id, title: "  " + label, line: i + 1))
        next += 1
      }
      // A changed project can still run the complete original bench.
      if items.count != milestones.count { items.removeAll() }
    }
    scenarios = items
  }

  private static let server = [
    ("// Test 1:", "ping", "Server list and ping"),
    ("// Test 2:", "probe", "Version probe"),
    ("// Test 3:", "login", "Login, world and keep-alive"),
    ("// Test 4:", "malformed", "Malformed input"),
    ("// Test 5:", "world", "Generated world"),
    ("// Test 6:", "inventory", "Breaking, placing and inventory"),
    ("// Test 7:", "reboot", "Changes after reboot"),
    ("// Test 8:", "flash", "Write-protected flash"),
    ("// Test 8b:", "drops", "Block drops"),
    ("// Test 8c:", "items", "Item entities"),
    ("// Test 9:", "reply", "Replies during streaming"),
    ("// Test 10:", "regen", "Regeneration"),
    ("// Test 11:", "logout", "Logout and movement"),
    ("// Test 12:", "migration", "Save migration"),
    ("// Test 13:", "health", "Health, damage and respawn"),
    ("// Test 14:", "plants", "Plant drops"),
    ("// Test 15:", "water", "Water and drowning"),
    ("// Test 16:", "fall", "Falling sand and gravel"),
    ("// Two sand blocks far from the spawn", "reload", "Water and far-coordinate reload"),
  ]

  private static let world = [
    ("run(\"build/world_r1_25565.hex\"", "start", "Default seed"),
    ("q_run = 1'b1;", "queries", "Alternate seed and 400 lookups"),
    ("// Saved spot (", "spot", "Saved spot"),
    ("// Far from the spawn", "far", "Distant spawn"),
    ("// Walking:", "refresh", "Refresh, teleport and wrapping"),
    ("// Spot beyond", "fallback", "Invalid spot fallback"),
  ]

  // Only watch control signals in long runs. Recording every clock edge
  // would swamp the preview with tens of millions of redundant samples.
  private static let probes = [
    "tb_mc_server":
      "gyr_play_st, dut.cstate, dut.parse_state, dut.fstate, dut.ws_state, tx_req, tx_len, tx_done, conn_reset",
    "tb_mc_worldgen": "dut.ph, start, seed, g_done, g_want, refresh, q_req, q_done, q_blk, q_wet",
    "tb_top":
      "dut.u_net.state, dut.u_net.txn_state, dut.u_net.u_mc.u_play.st, dut.u_flash.state, led",
    "tb_w5500_net": "dut.state, dut.txn_state, dut.u_mc.cstate",
    "tb_spi_flash": "dut.state, flash_csn, flash_sclk",
    "tb_w5500_spi": "dut.state, scs_n, sclk, mosi, miso, tx_byte, rx_byte",
    "tb_uart_status": "txd, ip_valid, ip_addr, world_ok, save_err",
  ]

  // A scenario depends on all earlier setup and checks in this bench.
  // Stop *before* entering the following scenario, never bypass setup.
  func instrument(
    in scratch: URL, through _: String? = nil, verilator: Bool = false,
    debugSignals: [String] = [], checkpoint: SimulationCheckpoint? = nil
  ) throws -> URL {
    guard let base = Self.probes[name] else { return file }
    let probes = ([base] + debugSignals).joined(separator: ", ")
    let source = read(file)
    var lines = source.components(separatedBy: "\n")
    guard
      let end = lines.lastIndex(where: { $0.trimmingCharacters(in: .whitespaces) == "endmodule" })
    else { return file }
    let trace = !source.contains("$dumpfile(")
    var hooks = ""
    if trace {
      // Repeating a 130+ bit one-hot vector for every transition would
      // exhaust the sample budget long before the water tests. Preserve the
      // active bit index and flag illegal or unknown states explicitly.
      if name == "tb_mc_server" {
        hooks += """
          wire [7:0] gyr_play_st = !$isunknown(dut.u_play.st) && $onehot(dut.u_play.st)
                                   ? $clog2(dut.u_play.st) : 8'hxx;

          """
      }
      hooks += """
        logic gyr_record_clock = 1;
        wire gyr_clk = gyr_record_clock && clk;

        """
      if verilator {
        hooks += try fastTrace(signals: "gyr_clk, \(probes)")
      } else {
        hooks += """
          initial begin
            $dumpfile("gyr.vcd");
            $dumplimit(15000000);
            $dumpvars(0, gyr_clk, \(probes));
            #1000 gyr_record_clock = 0;
          end
          """
      }
    }
    if name == "tb_mc_server" {
      hooks += "\n" + worldEventMonitor + "\n"
      hooks += """
        initial gyr_packet_ticks = $fopen("join_tx.times", "w");
        """
      guard let decl = lines.firstIndex(where: { $0.contains("dump_fd = 0;") }) else {
        throw Failure("Cannot instrument packet capture in tb_mc_server")
      }
      lines[decl] = "integer gyr_packet_ticks; " + lines[decl]
      for i in lines.indices where lines[i].contains("$fdisplay(dump_fd,") {
        lines[i] = "begin \(lines[i]) $fdisplay(gyr_packet_ticks, \"%0d\", $time * 1000); end"
      }
    }
    if let checkpoint {
      let defaults = trace ? base.components(separatedBy: ", ") : []
      hooks += checkpoint.hook(probes: Array((debugSignals + defaults).prefix(4)))
    }
    for (index, phase) in scenarios.enumerated() {
      // Runtime selection keeps one compiled image for every scenario.
      // The time stamps are stored in the replay manifest, in VCD ticks.
      var marker = "$display(\"GYR_START \(phase.key) %0t\", $time); $fflush(); "
      if checkpoint != nil { marker += "gyr_checkpoint(\"\(phase.key)\"); " }
      if index > 0 {
        let last = scenarios[index - 1].key
        marker =
          "if ($test$plusargs(\"gyr_stop=\(last)\")) begin $display(\"GYR_REACHED \(last)\"); $finish; end else begin \(marker)end "
      }
      lines[phase.line - 1] = marker + lines[phase.line - 1]
    }
    lines[end] = hooks + "\n" + lines[end]
    let copy = scratch.appendingPathComponent(file.lastPathComponent)
    let escaped = file.path.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(
      of: "\"", with: "\\\"")
    let instrumented = "\u{60}line 1 \"\(escaped)\" 0\n" + lines.joined(separator: "\n")
    try instrumented.write(to: copy, atomically: true, encoding: .utf8)
    return copy
  }
}
