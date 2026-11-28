// mote: check
// os.process (docs/os.md §6): a child's stdout through a pipe and its exit
// status; a child ended by a signal; a program that is not there. Run by
// ../../run.sh through `mote test`.
use os.file
use os.process
use os.sys
use std.str

#[test]
fn a_pipe_through_a_child() {
    let p = process.pipe().unwrap()
    let process.Pipe { read, write } = p
    var cmd = process.command("cmd.exe")
    process.arg(&mut cmd, "/c")
    process.arg(&mut cmd, "echo from a child& exit 7")
    process.stdout(&mut cmd, &write)
    let c = process.start(&cmd).unwrap()
    file.close(write).unwrap()   // the child holds the write end now
    var r = read
    var b: [u8; 32] = [0; 32]
    let n = file.read_all(&mut r, &mut b).unwrap()
    file.close(r).unwrap()
    assert(str.eq(&b[0..n], "from a child\r\n"))
    let st = process.wait(c).unwrap()
    assert(st.code == 7 && st.signal == 0 && !process.success(&st))
}

#[test]
fn a_child_ended_by_a_signal() {
    var cmd = process.command("cmd.exe")
    process.arg(&mut cmd, "/c")
    process.arg(&mut cmd, "exit -1073741819")
    let st = process.wait(process.start(&cmd).unwrap()).unwrap()
    assert(st.code == -1 && st.signal == 11)
}

#[test]
fn a_program_that_is_not_there() {
    let cmd = process.command("C:\\nonexistent\\mote-os-test.exe")
    match process.start(&cmd) {
        Ok(c) => {
            let _ = process.wait(c)
            assert(false)
        }
        Err(e) => assert(e.code == sys.ENOENT),
    }
}

#[test]
fn a_child_s_stderr_through_a_pipe() {
    let p = process.pipe().unwrap()
    let process.Pipe { read, write } = p
    var cmd = process.command("cmd.exe")
    process.arg(&mut cmd, "/c")
    process.arg(&mut cmd, "(echo oops)>&2")
    process.stderr(&mut cmd, &write)
    let c = process.start(&cmd).unwrap()
    file.close(write).unwrap()
    var r = read
    var b: [u8; 16] = [0; 16]
    let n = file.read_all(&mut r, &mut b).unwrap()
    file.close(r).unwrap()
    assert(str.eq(&b[0..n], "oops\r\n"))
    assert(process.success(&process.wait(c).unwrap()))
}

#[test]
fn too_many_arguments_is_e2big() {
    var cmd = process.command("cmd.exe")
    var i: u32 = 0
    while i < 40 {
        process.arg(&mut cmd, "x")
        i += 1
    }
    match process.start(&cmd) {
        Ok(c) => {
            let _ = process.wait(c)
            assert(false)
        }
        Err(e) => assert(e.code == sys.E2BIG),
    }
}

#[test]
fn an_argument_with_a_nul_is_einval() {
    var cmd = process.command("cmd.exe")
    let bad: [u8; 3] = [97, 0, 98]
    process.arg(&mut cmd, &bad)
    match process.start(&cmd) {
        Ok(c) => {
            let _ = process.wait(c)
            assert(false)
        }
        Err(e) => assert(e.code == sys.EINVAL),
    }
}
