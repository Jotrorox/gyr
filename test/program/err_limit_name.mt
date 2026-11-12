// mote: check --programs
// PROG_TEXT_MAX: a name in a body has at most 32 bytes.
program p {
    out data: 1 pin
    let a_name_that_is_longer_than_thirty_two_bytes = 1 // error@+0: a name in a program body has at most PROG_TEXT_MAX = 32 bytes
    loop { data = 1 }
}
