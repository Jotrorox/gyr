import Foundation

// Inserted only into the private Icarus copy of tb_mc_server. Sample the
// actual RTL commits and the login lookup before the world is streamed.
let worldEventMonitor = """
  integer gyr_event_log, gyr_events;
  initial begin
    gyr_event_log = $fopen("gyr-events.txt", "w");
    gyr_events = 0;
  end
  always @(posedge dut.player_ready) begin
    if (gyr_event_log && gyr_events < 4096) begin
      if (dut.spot_ok)
        $fdisplay(gyr_event_log, "join %0d %0d %0d %064h",
          $time, dut.world_seed, dut.u_play.pidx, dut.spot);
      else
        $fdisplay(gyr_event_log, "join %0d %0d %0d spawn",
          $time, dut.world_seed, dut.u_play.pidx);
      gyr_events = gyr_events + 1;
    end
  end
  always @(posedge clk) begin
    if (gyr_event_log && gyr_events < 4096) begin
      if (dut.u_play.st[dut.u_play.S_FW1] &&
          !(dut.u_play.w_air ? !dut.u_play.lk_found :
            (!dut.u_play.lk_found && dut.u_play.bcount == dut.u_play.BLK_CAP))) begin
        $fdisplay(gyr_event_log, "water %0d %0d %0d %0d %0d %0d %0d %0d",
          $time, dut.u_play.seed, dut.u_play.gt, $signed(dut.u_play.t_x),
          $signed({1'b0, dut.u_play.t_y}) - 64, $signed(dut.u_play.t_z),
          dut.u_play.w_air ? 16 : dut.u_play.w_lvl, 0);
        gyr_events = gyr_events + 1;
      end
      if (dut.u_play.st[dut.u_play.S_GF4]) begin
        $fdisplay(gyr_event_log, "fall %0d %0d %0d %0d %0d %0d %0d %0d",
          $time, dut.u_play.seed, dut.u_play.gt, $signed(dut.u_play.fc_x),
          $signed({1'b0, dut.u_play.fc_y}) - 64, $signed(dut.u_play.fc_z),
          $signed({1'b0, dut.u_play.fb_L}) - 64, dut.u_play.fb_lt);
        gyr_events = gyr_events + 1;
      end
    end
  end
  """

extension Project {
  func world(_ mode: String, seed: String, x: String, z: String) throws {
    let model = try local("tools/gen_world.py")
    guard exists(model) else { throw Failure("Open a MinePGA project with tools/gen_world.py") }
    let script = try bundledScript("gyr-world.py")
    let text = seed.isEmpty ? (mode == "world-events" ? "0" : "25565") : seed
    let number =
      text.lowercased().hasPrefix("0x")
      ? UInt32(text.dropFirst(2), radix: 16) : UInt32(text)
    guard let number, let ix = Int16(x.isEmpty ? "8" : x),
      let iz = Int16(z.isEmpty ? "8" : z)
    else { throw Failure("Use a 32-bit unsigned seed and block coordinates from -32768 to 32767") }
    let work = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
    try fm.createDirectory(at: work, withIntermediateDirectories: false)
    defer { try? fm.removeItem(at: work) }
    func preview(_ command: String) throws {
      _ = try run(
        "python3", ["-B", script.path, command, root.path, String(number), String(ix), String(iz)],
        cwd: work, seconds: 30)
    }
    if mode == "compare-world" {
      try prepare()
      try preview("bench")
      let rtl = try local("src/mc_worldgen.sv")
      let rom = try local("src/mc_gen_rom.hex")
      try fm.createDirectory(
        at: work.appendingPathComponent("src"), withIntermediateDirectories: false)
      try fm.copyItem(at: rom, to: work.appendingPathComponent("src/mc_gen_rom.hex"))
      _ = try run(
        "iverilog",
        [
          "-g2012", "-I", rtl.deletingLastPathComponent().path, "-s", "gyr_world", "-o",
          "probe.vvp", "probe.sv", rtl.path,
        ], cwd: work)
      _ = try run("vvp", ["probe.vvp"], cwd: work, seconds: 90)
    }
    if mode == "world-events" {
      let events = try local(".gyr/fpga/world-events.txt")
      guard exists(events),
        try events.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0 <= 1 << 20
      else {
        throw Failure("Run tb_mc_server first to capture player joins and world activity")
      }
    }
    try preview(mode)
    let report = work.appendingPathComponent("world.tsv")
    guard try report.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0 <= 2 << 20 else {
      throw Failure("World report exceeds 2 MiB")
    }
    let rows = read(report)
    guard rows.hasPrefix("M\t") else { throw Failure("Missing world map") }
    if mode == "compare-world" {
      let trace = output.appendingPathComponent("world.vcd")
      try Data(contentsOf: work.appendingPathComponent("world.vcd")).write(
        to: trace, options: .atomic)
      record("F", trace.lastPathComponent, "World comparison", trace.path)
      try waveform(trace)
    }
    for line in rows.split(separator: "\n") {
      let fields = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
      if fields.count == 5, ["M", "N", "V", "X"].contains(fields[0]),
        let cell = Int(fields[4]), (0...2304).contains(cell)
      {
        record(fields[0], fields[1], fields[2], fields[3], cell)
      }
    }
  }
}
