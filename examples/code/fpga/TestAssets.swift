import Foundation

private let romFiles = [
  "mc_join_rom.hex", "mc_join_rom.svh", "mc_gen_rom.hex", "mc_gen_rom.svh", "mc_item.svh",
  "mc_throw_rom.hex", "mc_palette.svh", "mc_health.svh", "mc_health_rom.hex",
]

// These vectors mirror the repository's bit-exact reference recipes. Keep
// them out of the user's build directory, which may contain manual runs.
private let references: [(name: String, parameters: [String])] = [
  ("world_r1_25565.hex", []),
  ("world_r1_deadbeef.hex", []),
  ("world_r1_deadbeef_spot.hex", ["--pos", "20.25", "70", "-3.5", "-135.5", "30"]),
  ("world_r1_deadbeef_far.hex", ["--pos", "1000.5", "90", "-20000.25", "10", "-5"]),
  ("rf_r1_a.hex", ["--refresh", "62", "-1251", "63", "-1251"]),
  ("rf_r1_b.hex", ["--refresh", "63", "-1251", "64", "-1250"]),
  ("rf_r1_c.hex", ["--refresh", "64", "-1250", "-2048", "2047"]),
  ("rf_r1_d.hex", ["--refresh", "-2048", "2047", "2047", "-2048"]),
  ("q_r1_deadbeef.hex", ["--queries", "400"]),
]

private func fileDate(_ url: URL) -> Date? {
  guard let info = try? url.resourceValues(forKeys: [.contentModificationDateKey, .fileSizeKey]),
    (info.fileSize ?? 0) > 0
  else { return nil }
  return info.contentModificationDate
}

private func assetState(_ url: URL, _ inputs: [URL]) -> String {
  guard let date = fileDate(url) else { return "MISSING" }
  for input in inputs {
    guard let changed = fileDate(input) else { return "INPUT MISSING" }
    if changed > date { return "STALE" }
  }
  return "READY"
}

extension Project {
  private var romScript: URL { root.appendingPathComponent("tools/gen_mc_rom.py") }

  private var clientJar: URL {
    if let file = settings["minecraftJar"] as? String {
      return URL(fileURLWithPath: (file as NSString).expandingTildeInPath, relativeTo: root)
    }
    return fm.homeDirectoryForCurrentUser.appendingPathComponent(
      "Library/Application Support/minecraft/versions/26.3/26.3.jar")
  }

  private var romInputs: [URL] { exists(clientJar) ? [romScript, clientJar] : [romScript] }
  private var referenceInputs: [URL] {
    ["tools/gen_world.py", "src/mc_gen_rom.hex", "src/mc_gen_rom.svh"].map {
      root.appendingPathComponent($0)
    }
  }

  // Timestamps alone cannot distinguish a checkout or ROM restored with
  // its old mtime. Keep a content stamp for each independent recipe.
  private func referenceSignature(_ args: [String]) throws -> String {
    var inputs = SimulationDigest()
    for file in referenceInputs { try inputs.add(file: file) }
    for arg in args { inputs.add(arg) }
    return inputs.value()
  }

  private func referenceState(_ url: URL, args: [String]) -> String {
    let state = assetState(url, referenceInputs)
    if state != "READY" { return state }
    let signature = url.appendingPathExtension("inputs")
    guard !url.isSymlink, !signature.isSymlink,
      let info = try? signature.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey]),
      info.isRegularFile == true, info.fileSize == 129,
      let expected = try? referenceSignature(args),
      let actual = try? SimulationDigest.checksum(url),
      read(signature) == expected + " " + actual
    else { return "STALE" }
    return "READY"
  }

  private func referenceArguments(_ index: Int) -> [String] {
    let ref = references[index]
    var args = ["--radius", "1"]
    if index > 0 { args += ["--seed", "0xDEADBEEF"] }
    args += ref.parameters
    if !ref.parameters.contains("--queries") { args.append("--hex") }
    return args
  }

  func reportAssets() {
    guard isMinePGA else {
      for name in settings["stagedFiles"] as? [String] ?? [] {
        guard let file = try? local(name) else {
          record("R", name, "INVALID")
          continue
        }
        record("R", name, exists(file) ? "READY" : "MISSING", file.path)
      }
      return
    }
    record("R", "MinePGA · ROMs", "Regenerate explicitly with your 26.3 client", romScript.path)
    for name in romFiles {
      let file = root.appendingPathComponent("src/" + name)
      record("R", name, assetState(file, romInputs), exists(file) ? file.path : romScript.path)
    }
    record("R", "Reference worlds", "Updated when needed by simulation", referenceInputs[0].path)
    for (index, ref) in references.enumerated() {
      let file = output.appendingPathComponent("refs/" + ref.name)
      record(
        "R", ref.name, referenceState(file, args: referenceArguments(index)),
        exists(file) ? file.path : referenceInputs[0].path)
    }
  }

  func checkAssets() throws {
    guard isMinePGA else { return }
    for name in romFiles {
      let file = root.appendingPathComponent("src/" + name)
      let state = assetState(file, romInputs)
      if state == "MISSING" {
        throw Failure("Missing \(name). Regenerate ROMs using your 26.3 client.")
      }
      if state != "READY" {
        record("L", "\(name) · \(state). Review ROMs before deploying.", "", file.path)
      }
    }
  }

  // This action is called exclusively after explicit confirmation in the UI.
  // Generate in a private copy and validate every output before publishing.
  func regenerateROMs() throws {
    guard isMinePGA, exists(romScript) else { throw Failure("No MinePGA ROM generator found") }
    guard exists(clientJar) else {
      throw Failure("Set minecraftJar to your Minecraft 26.3 client JAR in fpga.json")
    }
    let scratch = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    defer { try? fm.removeItem(at: scratch) }
    try fm.createDirectory(
      at: scratch.appendingPathComponent("tools"), withIntermediateDirectories: true)
    try fm.createDirectory(
      at: scratch.appendingPathComponent("src"), withIntermediateDirectories: true)
    let script = scratch.appendingPathComponent("tools/gen_mc_rom.py")
    try fm.copyItem(at: romScript, to: script)
    _ = try run("python3", [script.path, clientJar.path], cwd: scratch)
    let staging = try romFiles.map { name -> (URL, Data) in
      let input = scratch.appendingPathComponent("src/" + name)
      let dest = try local("src/" + name)
      guard !dest.isSymlink, !input.isSymlink, fileDate(input) != nil else {
        throw Failure("Invalid or missing generated ROM \(name)")
      }
      return (dest, try Data(contentsOf: input))
    }
    for (file, bytes) in staging { try bytes.write(to: file, options: .atomic) }
    record("L", "Regenerated \(staging.count) MinePGA ROM files")
    reportAssets()
  }

  func stageReferenceFiles(for name: String, in scratch: URL) throws {
    guard name == "tb_mc_worldgen" || name == "tb_mc_server" else { return }
    let cache = try local(".gyr/fpga/refs")
    let build = scratch.appendingPathComponent("build")
    guard !cache.isSymlink else { throw Failure("Linked reference cache") }
    try fm.createDirectory(at: cache, withIntermediateDirectories: true)
    try fm.createDirectory(at: build, withIntermediateDirectories: true)
    for (i, ref) in references.enumerated() {
      if i > 0 && name != "tb_mc_worldgen" { break }
      let dest = cache.appendingPathComponent(ref.name)
      let staged = build.appendingPathComponent(ref.name)
      let args = referenceArguments(i)
      if referenceState(dest, args: args) == "READY" {
        try fm.copyItem(at: dest, to: staged)
      } else {
        let inputs = try referenceSignature(args)
        _ = try run("python3", [referenceInputs[0].path] + args + [staged.path], cwd: root)
        guard fileDate(staged) != nil else { throw Failure("No output for \(ref.name)") }
        guard try referenceSignature(args) == inputs else {
          throw Failure("Reference inputs changed during generation. Run the test again.")
        }
        let stamp = inputs + " " + (try SimulationDigest.checksum(staged))
        try Data(contentsOf: staged).write(to: dest, options: .atomic)
        try stamp.write(
          to: dest.appendingPathExtension("inputs"), atomically: true, encoding: .utf8)
      }
    }
  }
}
