// mote: check --host macos-aarch64
// A pipe through a child process (docs/os.md §6): two pipes, the child
// (/bin/sh running tr) reading the first as its stdin and writing the
// second as its stdout, and its stderr a third, which a message on the
// child's fd 2 comes back through. main writes into the first pipe,
// closes its end (the child reads its end of file), reads everything back
// from the others and waits for the child's status. Each pipe end is a
// File, affine: every one is closed exactly once. On Linux the child is a
// fork whose execve's failure would come back through a pipe of its own;
// on macOS posix_spawn. run.sh runs it on both AArch64 hosts.
use os.file
use os.process
use os.stdio

fn main() -> u8 {
    let to = process.pipe().unwrap()
    let out = process.pipe().unwrap()
    let errs = process.pipe().unwrap()
    let process.Pipe { read: child_in, write: feed } = to
    let process.Pipe { read: back, write: child_out } = out
    let process.Pipe { read: eback, write: child_err } = errs
    var cmd = process.command("/bin/sh")
    process.arg(&mut cmd, "-c")
    process.arg(&mut cmd, "tr a-z A-Z; echo 'to stderr' >&2; exit 5")
    process.stdin(&mut cmd, &child_in)
    process.stdout(&mut cmd, &child_out)
    process.stderr(&mut cmd, &child_err)
    let child = process.start(&cmd).unwrap()
    // the child holds its ends now
    file.close(child_in).unwrap()
    file.close(child_out).unwrap()
    file.close(child_err).unwrap()
    var w = feed
    file.write(&mut w, "through a pipe and back\n").unwrap()
    file.close(w).unwrap()
    var r = back
    var b: [u8; 64] = [0; 64]
    let n = file.read_all(&mut r, &mut b).unwrap()
    file.close(r).unwrap()
    var e = eback
    var eb: [u8; 64] = [0; 64]
    let m = file.read_all(&mut e, &mut eb).unwrap()
    file.close(e).unwrap()
    let st = process.wait(child).unwrap()
    stdio.out("stdout: ")
    stdio.out(&b[0..n])
    stdio.out("stderr: ")
    stdio.out(&eb[0..m])
    st.code as u8
}
