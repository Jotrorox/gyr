// mote: check --host macos-aarch64
// The arguments and the environment (docs/os.md §6, docs/host.md §10.1):
// `mote run args.mt -- one "two words"` passes them to the program, which
// prints each after its name and MOTE_OS_ARG's value; its status is the
// number of arguments. run.sh runs it on both AArch64 hosts (in the
// container the variable is not set). A program that reads no argument
// has no such code in its _start: test/host/args_none.mt.
use os.env
use os.stdio
use std.fmt

fn main() -> u8 {
    var b: [u8; 128] = [0; 128]
    var a: [u8; 64] = [0; 64]
    var i: usize = 1
    while i < env.count() {
        let n = env.arg(i, &mut a).unwrap()
        let m = fmt.write(&mut b, "argument {}: {}\n", i, &a[0..n]).unwrap()
        stdio.out(&b[0..m])
        i += 1
    }
    match env.get("MOTE_OS_ARG", &mut a) {
        Some(n) => {
            let m = fmt.write(&mut b, "MOTE_OS_ARG={}\n", &a[0..n]).unwrap()
            stdio.out(&b[0..m])
        }
        None => stdio.out("MOTE_OS_ARG is not set\n"),
    }
    env.count() as u8
}
