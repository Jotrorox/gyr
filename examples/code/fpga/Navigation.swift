import Foundation

// Slang's addresses are local to one elaboration. Convert them to stable,
// one-based UTF-8 positions before combining simulation and RTL results.
struct Site: Hashable {
  let file: String
  let line: Int
  let column: Int
}
extension Symbol {
  var site: Site { Site(file: file, line: line, column: column) }
}

struct Bindings {
  var declarations: [Int: Site] = [:]
  var instances: [Site: String] = [:]
  var uses: [Site: Site] = [:]
  var connections: [Site: Set<Site>] = [:]

  mutating func collect(_ node: Object, root: URL, paths: [String: String], depth: Int = 0) {
    guard depth < 128, uses.count < 250_000 else { return }
    func start(_ item: Object) -> Site? {
      guard let path = item["source_file_start"] as? String,
        let line = item["source_line_start"] as? Int,
        let column = item["source_column_start"] as? Int
      else { return nil }
      let file = URL(fileURLWithPath: path, relativeTo: root).standardizedFileURL.path
      return Site(file: paths[file] ?? file, line: line, column: column)
    }
    if let symbol = node["symbol"] as? String, let first = symbol.firstIndex(of: " "),
      let id = Int(symbol[..<first]), let decl = declarations[id], var at = start(node)
    {
      // A hierarchical expression's source range includes its path prefix.
      if node["kind"] as? String == "HierarchicalValue",
        let end = node["source_column_end"] as? Int, let line = node["source_line_end"] as? Int
      {
        let n = symbol[symbol.index(after: first)...].utf8.count
        at = Site(file: at.file, line: line, column: end - n)
      }
      uses[at] = decl
    }
    if let port = node["port"] as? Object, let id = port["addr"] as? Int,
      let decl = declarations[id],
      let expr = node["expr"] as? Object, let at = start(expr)
    {
      connections[at, default: []].insert(decl)
    }
    for value in node.values {
      if let child = value as? Object {
        collect(child, root: root, paths: paths, depth: depth + 1)
      } else if let items = value as? [Object] {
        for item in items { collect(item, root: root, paths: paths, depth: depth + 1) }
      }
    }
  }

  mutating func merge(_ rtl: Bindings) {
    instances.merge(rtl.instances) { sim, _ in sim }
    uses.merge(rtl.uses) { sim, _ in sim }
    connections.merge(rtl.connections) { $0.union($1) }
  }
}

struct HDLNavigation {
  private var known: [Site: Symbol] = [:]
  private var modules: [String: Symbol] = [:]
  private var members: [String: [String: Symbol]] = [:]
  private var bindings = Bindings()
  private var loaded = Set<String>()
  private var targets: [Site: Site] = [:]
  private var references: [Site: Set<Site>] = [:]
  private var wildcards = Set<Site>()

  init(_ symbols: [Symbol] = [], _ bindings: Bindings = Bindings()) {
    self.bindings = bindings
    for s in symbols {
      if known[s.site] == nil || (s.kind == "Port" && known[s.site]?.kind != "Port") {
        known[s.site] = s
      }
      if s.kind == "Module" {
        if modules[s.name] == nil { modules[s.name] = s }
      } else if members[s.scope]?[s.name] == nil {
        members[s.scope, default: [:]][s.name] = s
      }
    }
  }

  // Completion can be requested while the source is temporarily invalid
  // (notably right after typing a dot). Use the latest elaborated scope.
  func completions(at: Site, qualifier: String, all: [Symbol]) -> [Symbol] {
    guard
      let enclosing = modules.values.filter({
        $0.file == at.file && ($0.line, $0.column) <= (at.line, at.column)
      }).max(by: { ($0.line, $0.column) < ($1.line, $1.column) })
    else { return all }
    let scope = qualifier.isEmpty ? enclosing.scope : enclosing.scope + "." + qualifier
    guard let local = members[scope] else { return all }
    let first = local.values.sorted { $0.name < $1.name }
    return qualifier.isEmpty ? first + all : first
  }

  func lookup(_ at: Site) -> Symbol? { known[targets[at] ?? at] }
  func locations(_ s: Symbol, includeDeclaration: Bool) -> [(Site, Int)] {
    var sites = references[s.site] ?? []
    if includeDeclaration { sites.insert(s.site) } else { sites.remove(s.site) }
    return sites.sorted {
      ($0.file, $0.line, $0.column) < ($1.file, $1.line, $1.column)
    }.prefix(4096).map { ($0, wildcards.contains($0) ? 2 : s.name.utf8.count) }
  }

  // The AST omits spelling locations for .port, .PARAM and some type
  // widths. Scan each requested buffer once, using its enclosing module
  // and Slang's instance sites to resolve those tokens. Strings and
  // comments never become references.
  mutating func load(_ file: String, overlays: [String: String]) {
    guard loaded.insert(file).inserted else { return }
    let bytes = Array((overlays[file] ?? read(URL(fileURLWithPath: file))).utf8)
    var i = 0
    var line = 1
    var start = 0
    var depth = 0
    var listDepth = 0
    var scope = ""
    var instance = ""
    var previous = ""
    var parameters = ""
    func ident(_ c: UInt8) -> Bool {
      c == 95 || c == 36 || (48...57).contains(c) || (65...90).contains(c) || (97...122).contains(c)
    }
    func advance() {
      if bytes[i] == 10 {
        line += 1
        start = i + 1
      }
      i += 1
    }
    while i < bytes.count && targets.count < 250_000 {
      let c = bytes[i]
      let next = i + 1 < bytes.count ? bytes[i + 1] : 0
      if c <= 32 {
        advance()
        continue
      }
      if c == 47 && next == 47 {
        while i < bytes.count && bytes[i] != 10 { advance() }
        continue
      }
      if c == 47 && next == 42 {
        i += 2
        while i < bytes.count {
          if bytes[i] == 42 && i + 1 < bytes.count && bytes[i + 1] == 47 {
            i += 2
            break
          }
          advance()
        }
        continue
      }
      if c == 34 {
        advance()
        while i < bytes.count {
          let byte = bytes[i]
          advance()
          if byte == 34 { break }
          if byte == 92 && i < bytes.count { advance() }
        }
        continue
      }
      let at = Site(file: file, line: line, column: i - start + 1)
      let first = i
      advance()
      if ident(c) { while i < bytes.count && ident(bytes[i]) { advance() } }
      if c == 46 && next == 42 { advance() }
      let token = String(decoding: bytes[first..<i], as: UTF8.self)
      defer { previous = token }
      switch token {
      case "endmodule", "endinterface", ";":
        if token != ";" { scope = "" }
        instance = ""
        parameters = ""
        depth = 0
        listDepth = 0
      case "#":
        parameters = modules[previous]?.scope ?? ""
      case "(":
        depth += 1
        if !parameters.isEmpty {
          instance = parameters
          parameters = ""
          listDepth = depth
        }
      case ")":
        if depth == listDepth {
          instance = ""
          listDepth = 0
        }
        depth = max(0, depth - 1)
      case ".*":
        wildcards.insert(at)
        for port in bindings.connections[at] ?? [] {
          references[port, default: []].insert(at)
          if let name = known[port]?.name, let local = members[scope]?[name] {
            references[local.site, default: []].insert(at)
          }
        }
      default:
        guard ident(c) else { continue }
        if let decl = known[at], decl.kind == "Module" { scope = decl.scope }
        if let child = bindings.instances[at] {
          instance = child
          listDepth = depth + 1
        }
        let named = previous == "." && depth == listDepth && !instance.isEmpty
        let member = named ? members[instance]?[token] : nil
        let resolved = bindings.uses[at].flatMap { known[$0] }
        let found = member ?? known[at] ?? resolved ?? members[scope]?[token] ?? modules[token]
        if let found, found.name == token {
          targets[at] = found.site
          references[found.site, default: []].insert(at)
          if named, let resolved, resolved.name == token {
            references[resolved.site, default: []].insert(at)
          }
        }
      }
    }
  }
}
