// mote: check --programs
// An 'out' pin group is driven, not read; 'inout' does both.
program p {
    out data: 1 pin
    in level: 1 pin
    loop {
        if data { // error@+0: 'data' is an 'out' pin group: the program drives it; make it 'inout' to read it
            wait 1
        }
    }
}
