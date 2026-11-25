// mote: check --host macos-aarch64
// os.file and os.process in one program (docs/os.md §4, §6): a file
// written and read back, then sorted by a child (/usr/bin/sort) that reads
// it as its stdin and writes into a pipe; main reads the pipe and prints
// it, and returns the child's status. run.sh runs it natively on macOS.
use os.file
use os.process
use os.stdio

const PATH: [u8; 22] = "/tmp/mote-os-files.mtx"

fn main() -> u8 {
    var f = file.create(&PATH).unwrap()
    file.write(&mut f, "pear\napple\nfig\n").unwrap()
    file.close(f).unwrap()
    let input = file.open(&PATH).unwrap()
    let p = process.pipe().unwrap()
    let process.Pipe { read, write } = p
    var cmd = process.command("/usr/bin/sort")
    process.stdin(&mut cmd, &input)
    process.stdout(&mut cmd, &write)
    let child = process.start(&cmd).unwrap()
    file.close(write).unwrap()
    file.close(input).unwrap()
    var r = read
    var b: [u8; 64] = [0; 64]
    let n = file.read_all(&mut r, &mut b).unwrap()
    file.close(r).unwrap()
    stdio.out(&b[0..n])
    file.remove(&PATH).unwrap()
    process.wait(child).unwrap().code as u8
}
