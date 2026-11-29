// os.stdio: the process's standard streams (docs/os.md §6). Writes go
// straight to the descriptor, whole: nothing is buffered, so nothing is
// lost when the process ends.

use hal.host.{Errno, STDERR_RAW, STDIN_RAW, STDOUT_RAW, fd_from_raw, fd_into_raw}

const EINTR: i32 = 4

fn write_all(raw: i32, data: &[u8]) -> Result<(), Errno> {
    let fd = fd_from_raw(raw)
    var at: usize = 0
    var r: Result<(), Errno> = Ok(())
    while at < data.len() {
        match sys_write(&fd, &data[at..data.len()]) {
            Ok(n) => { at += n }
            Err(e) => {
                if e.code != EINTR {
                    r = Err(e)
                    break
                }
            }
        }
    }
    let _ = fd_into_raw(fd)
    r
}

// data, all of it, to stdout; an error is dropped (a closed stdout).
pub fn out(data: &[u8]) { let _ = write_all(STDOUT_RAW, data) }

// data, all of it, to stderr.
pub fn err(data: &[u8]) { let _ = write_all(STDERR_RAW, data) }

// data to stdout, with the error.
pub fn write_out(data: &[u8]) -> Result<(), Errno> { write_all(STDOUT_RAW, data) }

// Reads at most buf.len() bytes of stdin: 0 at its end.
pub fn read_in(buf: &mut [u8]) -> Result<usize, Errno> {
    let fd = fd_from_raw(STDIN_RAW)
    let r = sys_read(&fd, buf)
    let _ = fd_into_raw(fd)
    r
}

// The standard streams as byte sinks, fmt.sink's Write (docs/os.md §6,
// docs/fmt.md §11.5): `sink.print(&mut stdio.stdout(), "n = {}\n", n)`.
pub struct Stdout { raw: i32 }

pub fn stdout() -> Stdout { Stdout { raw: STDOUT_RAW } }

pub fn stderr() -> Stdout { Stdout { raw: STDERR_RAW } }

// data, all of it; false when the stream failed.
pub fn write(s: &mut Stdout, data: &[u8]) -> bool { write_all(s.raw, data).is_ok() }
