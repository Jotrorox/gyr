// mote: check --programs
// next(n) takes 1 to the stream's width of bits.
program p {
    in tx: u8
    out data: 1 pin
    loop {
        data = tx.next(9) // error@+0: expected a number of bits from 1 to 8, found '9'
    }
}
