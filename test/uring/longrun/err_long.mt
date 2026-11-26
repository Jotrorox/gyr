// mote: check
// mote.toml's [run] container holds more than 511 bytes: an error naming
// CFG_CONTAINER_MAX, where the command was once cut at 127 bytes and the
// image's name with it (docs/host.md §10).
fn main() {}
