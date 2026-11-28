// mote: check --host windows-x86_64
// files.mt on Windows (docs/windows.md §8): a file written and read back,
// then sorted by a child (cmd.exe running sort) that reads it as its
// stdin and writes into a pipe; main reads the pipe and prints it without
// the CRs sort writes, and returns the child's status. The file is in the
// directory the run is in (test/windows/remote.sh's own).
use os.file
use os.process
use os.signal
use os.stdio
use std.fmt

fn main() -> u8 {
    var pb: [u8; 48] = [0; 48]   // a name of this process's own
    let pn = fmt.write(&mut pb, "mote-os-files-{}", signal.id()).unwrap()
    let path = &pb[0..pn]
    var f = file.create(path).unwrap()
    file.write(&mut f, "pear\napple\nfig\n").unwrap()
    file.close(f).unwrap()
    let input = file.open(path).unwrap()
    let p = process.pipe().unwrap()
    let process.Pipe { read, write } = p
    var cmd = process.command("cmd.exe")
    process.arg(&mut cmd, "/c")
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
    var o: [u8; 64] = [0; 64]
    var m: usize = 0
    var i: usize = 0
    while i < n {
        if b[i] != 13 {
            o[m] = b[i]
            m += 1
        }
        i += 1
    }
    stdio.out(&o[0..m])
    file.remove(path).unwrap()
    process.wait(child).unwrap().code as u8
}
