// mote: check
// Names a dependency may not take: a standard library module that is not
// a driver, std itself, a module of the project; and one name asked for
// from two places: gauge here and in meter's mote.toml (docs/deps.md §2).
// error@2: dependency 'bytes' has the name of the standard library's module std.bytes; only drivers (std/drivers/NAME) can be shadowed
// error@3: dependency 'std' has the name of the standard library's module std; only drivers (std/drivers/NAME) can be shadowed
// error@4: dependency 'local' clashes with the project's own module local
// error@7: dependency 'gauge' is asked for twice, from different places

fn main() -> never {
    loop {}
}
