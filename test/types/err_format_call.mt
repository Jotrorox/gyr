// mote: check
// A format call's arguments are counted against its placeholders.
use fmt

fn line(out: &mut [u8], seq: u16) -> Result<usize, fmt.Full> {
    // error@+1: the format string has 2 placeholders, and the call gives 1 argument
    fmt.write(out, "{} of {}", seq)
}
