import Foundation

private func location(_ path: String, _ line: Int, _ column: Int, _ size: Int) -> Object {
  let a = max(0, column - 1)
  let row = max(0, line - 1)
  return [
    "uri": URL(fileURLWithPath: path).absoluteString,
    "range": [
      "start": ["line": row, "character": a], "end": ["line": row, "character": a + size],
    ],
  ]
}

private func send(_ body: Object) throws {
  let data = try JSONSerialization.data(
    withJSONObject: body.merging(["jsonrpc": "2.0"]) { old, _ in old })
  try FileHandle.standardOutput.write(
    contentsOf: Data("Content-Length: \(data.count)\r\n\r\n".utf8) + data)
}

private struct Session {
  var root = fm.homeDirectoryForCurrentUser
  var docs: [String: String] = [:]
  var published = Set<String>()
  var index: [Symbol] = []
  var navigation = HDLNavigation()
  var units: [String] = []
  var active = ""
  var pending = false
  var lint = false

  mutating func update() throws {
    pending = false
    var diagnostics: [Issue] = []
    do {
      let current = URL(fileURLWithPath: active)
      let base = root.standardizedFileURL
      let folder =
        current.path.hasPrefix(base.path + "/") ? base : current.deletingLastPathComponent()
      let p = try Project(root: folder, source: current)
      let files = (p.files + p.tests).map(\.path)
      if files != units {
        index = []
        navigation = HDLNavigation()
      }
      units = files
      let sim = !p.tests.isEmpty && !p.preferredTestbench(overlays: docs).isEmpty
      var design = try p.analyze(overlays: docs, simulation: sim, lint: lint, navigation: true)
      let uncovered =
        p.files.contains { $0.path == active } && !design.symbols.contains { $0.file == active }
      if sim
        && (p.constraint != nil || uncovered || p.settings["synthesisDefines"] != nil
          || p.settings["synthesisIncludes"] != nil)
      {
        let rtl = try p.analyze(overlays: docs, navigation: true)
        for issue in rtl.issues
        where issue.path == p.constraint?.path || issue.severity == 1 || uncovered {
          if design.issues.contains(where: {
            $0.path == issue.path && $0.line == issue.line && $0.column == issue.column
              && $0.message == issue.message && $0.severity == issue.severity
          }) {
            continue
          }
          design.issues.append(issue)
        }
        design.symbols += rtl.symbols
        design.bindings.merge(rtl.bindings)
      }
      diagnostics = design.issues
      if !design.symbols.isEmpty {
        index = design.symbols
        navigation = HDLNavigation(index, design.bindings)
      } else {
        navigation = HDLNavigation(index)
      }
    } catch {
      index = []
      navigation = HDLNavigation()
      diagnostics = [Issue(path: active, line: 1, column: 1, message: error.localizedDescription)]
    }
    lint = false
    let grouped = Dictionary(grouping: diagnostics, by: \.path)
    for file in published.union(grouped.keys) {
      let list = (grouped[file] ?? []).prefix(1000).map { issue -> Object in
        [
          "range": location(file, issue.line, issue.column, 1)["range"]!, "message": issue.message,
          "severity": issue.severity,
        ]
      }
      try send([
        "method": "textDocument/publishDiagnostics",
        "params": ["uri": URL(fileURLWithPath: file).absoluteString, "diagnostics": list],
      ])
    }
    published = Set(grouped.keys)
  }

  mutating func handle(_ message: Object) throws {
    guard let method = message["method"] as? String else { return }
    let params = message["params"] as? Object ?? [:]
    let doc = params["textDocument"] as? Object ?? [:]
    let file = (doc["uri"] as? String).flatMap { URL(string: $0)?.standardizedFileURL.path } ?? ""
    let pos = params["position"] as? [String: Int] ?? [:]
    let row = pos["line"] ?? 0
    let col = pos["character"] ?? 0
    func reply(_ value: Any) throws {
      if let id = message["id"] { try send(["id": id, "result": value]) }
    }
    switch method {
    case "initialize":
      if let uri = params["rootUri"] as? String, let url = URL(string: uri) { root = url }
      let caps: Object = [
        "positionEncoding": "utf-8", "textDocumentSync": 1, "hoverProvider": true,
        "definitionProvider": true, "referencesProvider": true,
        "documentSymbolProvider": true, "workspaceSymbolProvider": true,
        "completionProvider": ["triggerCharacters": ["."]],
      ]
      try reply(["capabilities": caps])
    case "textDocument/didOpen", "textDocument/didChange", "textDocument/didSave",
      "textDocument/didClose":
      if method.hasSuffix("Close") {
        docs[file] = nil
        if active == file { active = docs.keys.sorted().first ?? "" }
        if docs.isEmpty {
          index = []
          units = []
          navigation = HDLNavigation()
          for old in published {
            try send([
              "method": "textDocument/publishDiagnostics",
              "params": [
                "uri": URL(fileURLWithPath: old).absoluteString, "diagnostics": [] as [Object],
              ],
            ])
          }
          published = []
        }
      } else {
        if let text = doc["text"] as? String ?? (params["contentChanges"] as? [Object])?.first?[
          "text"] as? String
        {
          docs[file] = text
        }
        active = file
      }
      pending = !docs.isEmpty
      if method.hasSuffix("Save") || method.hasSuffix("Open") { lint = true }
    case "textDocument/hover", "textDocument/completion", "textDocument/definition",
      "textDocument/references",
      "textDocument/documentSymbol", "workspace/symbol":
      let complete = method.hasSuffix("completion")
      // Focusing an already-open testbench does not send didOpen again.
      // Bind requests to their own file instead of the last edited tab.
      let focused = file != active && docs[file] != nil
      if focused { active = file }
      if focused || (pending && (index.isEmpty || !complete)) { try update() }
      let lines = (docs[file] ?? "").split(separator: "\n", omittingEmptySubsequences: false)
      let bytes = row >= 0 && row < lines.count ? Array(lines[row].utf8) : []
      var a = max(0, min(col, bytes.count))
      var b = a
      func ident(_ c: UInt8) -> Bool {
        c == 95 || c == 36 || (48...57).contains(c) || (65...90).contains(c)
          || (97...122).contains(c)
      }
      while a > 0 && ident(bytes[a - 1]) { a -= 1 }
      while b < bytes.count && ident(bytes[b]) { b += 1 }
      let word = String(decoding: bytes[a..<b], as: UTF8.self)
      let prefix = String(decoding: bytes[a..<max(a, min(col, b))], as: UTF8.self)
      let symbols = index.filter { $0.file == file } + index.filter { $0.file != file }
      var seen = Set<String>()
      if complete {
        var out: [Object] = []
        var qualifier = ""
        if a > 0 && bytes[a - 1] == 46 {
          var start = a - 1
          while start > 0 && (ident(bytes[start - 1]) || bytes[start - 1] == 46) { start -= 1 }
          qualifier = String(decoding: bytes[start..<(a - 1)], as: UTF8.self)
        }
        let at = Site(file: file, line: row + 1, column: a + 1)
        for sym in navigation.completions(at: at, qualifier: qualifier, all: symbols)
        where sym.name.hasPrefix(prefix) && seen.insert(sym.name).inserted {
          out.append(["label": sym.name, "detail": sym.info])
          if out.count == 96 { break }
        }
        try reply(["isIncomplete": out.count == 96, "items": out] as Object)
      } else if method.hasSuffix("Symbol") || method.hasSuffix("/symbol") {
        let query = params["query"] as? String ?? ""
        var out: [Object] = []
        for sym in symbols
        where (file == "" || sym.file == file)
          && (query.isEmpty || sym.name.localizedCaseInsensitiveContains(query))
          && seen.insert(sym.file + ":" + String(sym.line) + sym.name).inserted
        {
          out.append([
            "name": sym.name, "kind": sym.kind == "Module" ? 2 : 13, "containerName": sym.scope,
            "location": location(sym.file, sym.line, sym.column, sym.name.utf8.count),
          ])
          if out.count == 2000 { break }
        }
        try reply(out)
      } else {
        navigation.load(file, overlays: docs)
        guard !word.isEmpty,
          let s = navigation.lookup(Site(file: file, line: row + 1, column: a + 1)),
          s.name == word
        else {
          try reply(NSNull())
          return
        }
        if method.hasSuffix("references") {
          for path in Set(units + Array(docs.keys) + [s.file]).sorted() {
            navigation.load(path, overlays: docs)
          }
          let context = params["context"] as? Object
          let include = context?["includeDeclaration"] as? Bool ?? true
          let refs = navigation.locations(s, includeDeclaration: include)
          try reply(refs.map { location($0.0.file, $0.0.line, $0.0.column, $0.1) })
        } else if method.hasSuffix("hover") {
          try reply(["contents": s.info])
        } else {
          try reply(location(s.file, s.line, s.column, s.name.utf8.count))
        }
      }
    case "exit": exit(0)
    default: try reply(NSNull())
    }
  }
}

// Read framed LSP messages. Wait for a pause in editing before elaborating
// the current buffers. Completion can use the previous successful snapshot.
func serve() throws {
  var session = Session()
  var bytes = Data()
  let separator = Data("\r\n\r\n".utf8)
  while !cancelled {
    var item = pollfd(fd: 0, events: Int16(POLLIN), revents: 0)
    let ready = poll(&item, 1, session.pending ? 220 : 1000)
    if ready == 0 {
      if session.pending { try session.update() }
      continue
    }
    if ready < 0 { return }
    let chunk = FileHandle.standardInput.availableData
    if chunk.isEmpty { return }
    bytes.append(chunk)
    guard bytes.count <= 64 << 20 else { throw Failure("LSP frame exceeds 64 MiB") }
    while let boundary = bytes.range(of: separator) {
      let header = String(decoding: bytes[..<boundary.lowerBound], as: UTF8.self)
      guard let m = matches(#"(?i)Content-Length:\s*(\d+)"#, header).first, let n = Int(m[1]),
        n <= 64 << 20
      else { return }
      let start = boundary.upperBound
      if bytes.endIndex - start < n { break }
      let message = try JSONSerialization.jsonObject(with: bytes[start..<(start + n)]) as? Object
      bytes.removeSubrange(..<(start + n))
      if let message { try session.handle(message) }
    }
  }
}
