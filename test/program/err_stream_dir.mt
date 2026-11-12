// mote: check --programs
// An 'in' stream carries words from the CPU: the program reads it.
program p {
    in tx: u32
    loop {
        tx.push(1) // error@+0: 'tx' is an 'in' stream, from the CPU: the program reads it with tx.next()
    }
}
