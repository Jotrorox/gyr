import Foundation

extension Project {
  // Explicit action only. Importing the user's decoder executes Python from
  // the project, even though the capture itself is just hexadecimal bytes.
  func inspectPackets() throws {
    let script = try bundledScript("packets.py")
    guard exists(try local("tb/decode_mc_stream.py")) else {
      throw Failure("Open a MinePGA project with tb/decode_mc_stream.py")
    }
    let captures = [".gyr/fpga/join_tx.hex", "build/join_tx.hex"]
    guard let capture = try captures.lazy.map({ try local($0) }).first(where: exists) else {
      throw Failure("Run tb_mc_server in Tests or supply build/join_tx.hex from +txdump")
    }
    guard try capture.resourceValues(forKeys: [.fileSizeKey]).fileSize != 0 else {
      throw Failure("No captured packets. Run the login scenario of tb_mc_server in Tests.")
    }
    let times = try local(relative(capture.deletingPathExtension().appendingPathExtension("times")))
    let scratch = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
    try fm.createDirectory(at: scratch, withIntermediateDirectories: false)
    defer { try? fm.removeItem(at: scratch) }
    let report = scratch.appendingPathComponent("packets.tsv")
    var arguments = ["-B", "-I", script.path, capture.path, report.path]
    if let reference = settings["packetExpected"] as? String {
      arguments.append(try local(reference).path)
    }
    _ = try run("python3", arguments, cwd: root, seconds: 120)

    // Keep the worker's stdout protocol separate from arbitrary script output.
    let trace = try local(".gyr/fpga/tb_mc_server.vcd")
    let linked =
      capture.deletingLastPathComponent().path == output.path && exists(trace) && exists(times)
    let properties = try report.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey])
    guard properties.isRegularFile == true, !report.isSymlink,
      let n = properties.fileSize, n > 0, n <= 29 << 20
    else {
      throw Failure("Packet report is missing or exceeds 29 MiB")
    }
    let data = try String(contentsOf: report, encoding: .utf8)
    var complete = false
    for line in data.split(separator: "\n") {
      let fields = line.split(separator: "\t", omittingEmptySubsequences: false)
      guard !complete, fields.count == 5, ["J", "Q", "j", "C"].contains(fields[0]),
        let index = UInt32(fields[4])
      else { throw Failure("Invalid packet report") }
      if fields[0] == "C" {
        complete = true
        let timed = linked && fields[3] == "ps"
        record("C", String(fields[1]), String(fields[2]), timed ? trace.path : "", Int(index))
        if index == 0 {
          throw Failure("Packet validation failed. See the flagged frames in Packets.")
        }
      } else {
        record(
          String(fields[0]), String(fields[1]), String(fields[2]), String(fields[3]), Int(index))
      }
    }
    guard complete else { throw Failure("Incomplete packet report") }
  }
}
