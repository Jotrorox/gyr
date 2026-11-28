// mote: check --host windows-x86_64
// pipe.mt on Windows (docs/windows.md §8): three pipes through a child
// process (cmd.exe running sort, then an echo to its stderr and exit 5):
// its stdin fed through the first, its stdout and its stderr read back
// through the others, its status 5. The CRs cmd.exe and sort write are
// left out of what is printed.
use os.file
use os.process
use os.stdio

fn out_lf(b: &[u8]) {
    var o: [u8; 64] = [0; 64]
    var m: usize = 0
    var i: usize = 0
    while i < b.len() && m < 64 {
        if b[i] != 13 {
            o[m] = b[i]
            m += 1
        }
        i += 1
    }
    stdio.out(&o[0..m])
}

fn main() -> u8 {
    let to = process.pipe().unwrap()
    let out = process.pipe().unwrap()
    let errs = process.pipe().unwrap()
    let process.Pipe { read: child_in, write: feed } = to
    let process.Pipe { read: back, write: child_out } = out
    let process.Pipe { read: eback, write: child_err } = errs
    var cmd = process.command("cmd.exe")
    process.arg(&mut cmd, "/c")
    process.arg(&mut cmd, "sort & (echo to stderr)>&2 & exit 5")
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
    out_lf(&b[0..n])
    stdio.out("stderr: ")
    out_lf(&eb[0..m])
    st.code as u8
}
