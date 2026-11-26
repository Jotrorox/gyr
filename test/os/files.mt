// mote: check --host macos-aarch64
// os.file and os.process in one program (docs/os.md §4, §6): a file
// written and read back, then sorted by a child (sort, through /bin/sh)
// that reads it as its stdin and writes into a pipe; main reads the pipe
// and prints it, and returns the child's status. run.sh runs it on both
// AArch64 hosts.
use os.file
use os.process
use os.signal
use os.stdio
use std.fmt

fn main() -> u8 {
    var pb: [u8; 48] = [0; 48]   // a name of this process's own
    let pn = fmt.write(&mut pb, "/tmp/mote-os-files-{}", signal.id()).unwrap()
    let path = &pb[0..pn]
    var f = file.create(path).unwrap()
    file.write(&mut f, "pear\napple\nfig\n").unwrap()
    file.close(f).unwrap()
    let input = file.open(path).unwrap()
    let p = process.pipe().unwrap()
    let process.Pipe { read, write } = p
    var cmd = process.command("/bin/sh")
    process.arg(&mut cmd, "-c")
    process.arg(&mut cmd, "sort")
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
    file.remove(path).unwrap()
    process.wait(child).unwrap().code as u8
}
