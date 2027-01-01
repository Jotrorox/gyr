import Foundation

extension Project {
  func checkpoint(selection: String) throws {
    guard isMinePGA else {
      throw Failure("Live checkpoints require a MinePGA server or worldgen bench.")
    }
    if !selection.isEmpty { return try testAction("checkpoint", selection: selection) }
    let server = tests.contains { $0.deletingPathExtension().lastPathComponent == "tb_mc_server" }
    let bench =
      server && preferredTestbench() != "tb_mc_worldgen" ? "tb_mc_server" : "tb_mc_worldgen"
    try testAction("checkpoint", selection: bench)
  }
}

// A checkpoint owns no saved simulator image. The blocked system task keeps
// the same vvp process, event queue, memories and open files until resumed.
struct SimulationCheckpoint {
  let bench: TestBench
  let first: TestScenario

  init(bench: TestBench, target: String?) throws {
    guard let first = bench.scenarios.first(where: { target == nil || $0.key == target }) else {
      throw Failure("Choose a MinePGA server or worldgen scenario for live checkpoints.")
    }
    self.bench = bench
    self.first = first
  }

  // The target is a runtime argument so every phase can reuse one image.
  // Read only the two editor commands. vvp -N disables its own command prompt.
  func hook(probes: [String]) -> String {
    let values = probes.map { " \($0)=0x%0h" }.joined()
    let args = probes.map { ", " + $0 }.joined()
    return """

      bit gyr_stepping = 0, gyr_run_to_end = 0;
      task automatic gyr_checkpoint(input string phase);
        string target;
        reg [127:0] command;
        integer length;
        begin
          if (!$value$plusargs("gyr_checkpoint=%s", target))
            $fatal(1, "Missing checkpoint target");
          if (!gyr_run_to_end && (gyr_stepping || phase == target)) begin
            $display("GYR_PAUSE %s %0t\(values)", phase, $time\(args));
            $fflush();
            length = $fgets(command, 32'h8000_0000);
            if (length == 0) $fatal(1, "Checkpoint input closed");
            else if (command == "next\\n") gyr_stepping = 1;
            else if (command == "continue\\n") gyr_run_to_end = 1;
            else $fatal(1, "Expected next or continue at checkpoint");
            $display("GYR_RESUME %s %0t", phase, $time);
            $fflush();
          end
        end
      endtask
      """
  }

  func report(_ line: String) {
    let fields = line.split(separator: " ", maxSplits: 3)
    guard fields.count >= 3, let tick = UInt64(fields[2]),
      let phase = bench.scenarios.first(where: { $0.key == fields[1] })
    else { return }
    let status = fields[0] == "GYR_PAUSE" ? "PAUSED" : "RUNNING"
    let values = fields.count == 4 ? " · " + fields[3] : ""
    let title = phase.title.trimmingCharacters(in: .whitespaces)
    record("k", status, "\(title) · tick \(tick)\(values)", bench.file.path, phase.line)
    fflush(stdout)
  }
}
