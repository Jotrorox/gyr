// mote: check
// What [deps] refuses, each at its line of mote.toml (docs/deps.md §2).
// error@2: dependency 'a' follows a branch, which moves, so the build would not be reproducible: pin a tag = or a rev =
// error@3: dependency 'b' is a version, which needs a registry, and there is none in Phase 2: write { path = "..." } or { git = "...", tag = "..." }
// error@4: dependency 'c' is a git repository and needs a tag = or a rev = to pin it
// error@5: dependency 'd': rev must be a full commit id (40 hex digits), not 'abc123'
// error@6: unknown key 'version' in dependency 'e'; expected path, or git with tag or rev
// error@7: dependency 'f' has both path and git (or one twice): it is one or the other
// error@8: dependency 'g' is a path, so it takes no tag or rev
// error@9: dependency 'h' has both a tag and a rev: pin one
// error@10: dependency 'i' needs path = "..." or git = "..."
// error@11: dependency 'a' is listed twice in [deps]
// error@12: dependency 'j' must be an inline table on one line, as in { path = "../j" }
// error@14: [deps] takes one line per dependency, as in name = { path = "..." }, not subtables

fn main() -> never {
    loop {}
}
