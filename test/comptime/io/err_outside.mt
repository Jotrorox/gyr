// mote: check
// A read outside the project is an error that names the path, whether or
// not the file exists; nothing is written to mote.lock.
// error@+1: io.read: '../../secret.txt' is outside the project; comptime reads only files under the directory of mote.toml and the directories in [comptime] allow
const SECRET: Str = io.read("../../secret.txt")
// error@+1: io.read_bytes: '/etc/hosts' is outside the project; comptime reads only files under the directory of mote.toml and the directories in [comptime] allow
const HOSTS: [u8] = io.read_bytes("/etc/hosts")
// error@+1: io.read: cannot read 'assets/missing.txt': No such file or directory
const MISSING: Str = io.read("assets/missing.txt")
// error@+1: io.read: cannot read 'assets': not a regular file
const DIR: Str = io.read("assets")
struct Glyph wire { w: u8, bits: u16be }
// error@+1: 2 bytes cannot be read as Glyph, which is 3 bytes
const SHORT: Glyph = io.read_bytes("assets/data.bin")[0..2].as(Glyph)
