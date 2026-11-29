// os.env: the program's arguments and environment (docs/os.md §6), as the
// OS gave them to the process: argv's and envp's strings, read where they
// are. Reading them is what makes _start keep argc, argv and envp
// (hal.host.ARGS, docs/host.md §10.1): a program that never calls these
// has no such code. One file for every host: on Linux _start finds them
// on the initial stack, on macOS dyld passes them to it.

use hal.host

// The number of arguments, the program's name (argument 0) included.
pub fn count() -> usize { host.ARGS[0] }

// The length of the NUL-terminated string at p.
fn c_len(p: usize) -> usize {
    var n: usize = 0
    while host.mem_u8(p + n) != 0 {
        n += 1
    }
    n
}

// Copies the C string at p into buf, cut to buf's length: the bytes
// copied.
fn copy_c(p: usize, buf: &mut [u8]) -> usize {
    let n = c_len(p)
    var i: usize = 0
    while i < n && i < buf.len() {
        buf[i] = host.mem_u8(p + i)
        i += 1
    }
    i
}

fn arg_at(i: usize) -> usize { host.mem_word(host.ARGS[1] + i * 8) }

// Argument i, copied into buf: Some(the bytes copied, buf[0..n]), or None
// past the last. An argument longer than buf is cut (arg_len says).
pub fn arg(i: usize, buf: &mut [u8]) -> Option<usize> {
    if i >= count() {
        return None
    }
    Some(copy_c(arg_at(i), buf))
}

// The length of argument i, or None past the last.
pub fn arg_len(i: usize) -> Option<usize> {
    if i >= count() {
        return None
    }
    Some(c_len(arg_at(i)))
}

// get(name, buf): the value of the environment variable name, copied
// into buf and cut to it: Some(the bytes copied), or None when it is not
// set.
pub fn get(name: &[u8], buf: &mut [u8]) -> Option<usize> {
    let envp = host.ARGS[2]
    if envp == 0 {
        return None
    }
    var k: usize = 0
    loop {
        let p = host.mem_word(envp + k * 8)
        if p == 0 {
            return None
        }
        // NAME=VALUE: name, then '='
        var i: usize = 0
        while i < name.len() && host.mem_u8(p + i) == name[i] {
            i += 1
        }
        if i == name.len() && host.mem_u8(p + i) == 61 {
            return Some(copy_c(p + i + 1, buf))
        }
        k += 1
    }
}

// envp as the OS gave it, for a child that gets the same environment
// (os.process).
pub fn envp() -> usize { host.ARGS[2] }

// The arguments one after another, argument 0 (the program) first:
//
//     var a = env.args()
//     while let Some(n) = env.next(&mut a, &mut buf) { … buf[0..n] … }
pub struct Args {
    at: usize,
}

pub fn args() -> Args { Args { at: 0 } }

// The next argument, copied into buf and cut to it: Some(the bytes
// copied), or None after the last.
pub fn next(a: &mut Args, buf: &mut [u8]) -> Option<usize> {
    let r = arg(a.at, buf)
    if r.is_some() {
        a.at += 1
    }
    r
}
