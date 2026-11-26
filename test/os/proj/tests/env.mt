// mote: check
// os.env (docs/os.md §6): the arguments, through count, arg and the Args
// iterator — a test image's argument 0 is its own path, and its argument
// 1 the test's number — and a variable that is not set. Run by
// ../../run.sh through `mote test`, on each host.
use os.env

#[test]
fn the_arguments_one_after_another() {
    assert(env.count() >= 1)
    var a = env.args()
    var buf: [u8; 256] = [0; 256]
    var n: usize = 0
    while let Some(k) = env.next(&mut a, &mut buf) {
        assert(k == env.arg_len(n).unwrap() || k == 256)
        n += 1
    }
    assert(n == env.count())
    assert(env.arg(n, &mut buf).is_none())
}

#[test]
fn a_variable_that_is_not_set() {
    var buf: [u8; 8] = [0; 8]
    assert(env.get("MOTE_OS_SURELY_NOT_SET", &mut buf).is_none())
}
