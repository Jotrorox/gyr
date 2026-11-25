// mote: ir --verify --host macos-aarch64
// A host manifest's libSystem imports (docs/host.md §9, docs/ir.md §4):
// each sys_NAME is `intrinsic import.SYMBOL(…)`, the C name from IMPORTS,
// every argument an i64 word; a Result<T, Errno> is Err when the call
// gives -1 (in the low 32 bits for an int), the errno read through
// libSystem's __error(), itself an import.
use hal.host.{fd_from_raw, fd_into_raw, STDERR_RAW}

fn main() -> u8 {
    let err = fd_from_raw(STDERR_RAW)
    let r = sys_write(&err, "hi\n")
    let _ = fd_into_raw(err)
    let k = sys_kqueue()
    var buf: [u8; 4] = [0; 4]
    sys_arc4random_buf(&mut buf)
    match k {
        Ok(fd) => match sys_close(fd) {
            Ok(_) => buf[0],
            Err(e) => e.code as u8,
        },
        Err(e) => match r {
            Ok(n) => n as u8,
            Err(_) => e.code as u8,
        },
    }
}
