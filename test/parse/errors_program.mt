// mote: parse
// program bodies stay tokens, but their brackets must nest (and count
// against MAX_DEPTH like any other nesting); the header lines are parsed.
program crossed {
    out data: 1 pin
    loop {
        data = (1 } // error@+0: '}' does not close the '(' at 7:16
    }
}

program deep {
    // error@+1: nesting is too deep
    wait ((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((1))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))
}

program shifty {
    in tx: u32 shift up 3 // error@+0: expected 'left' or 'right' after 'shift', found identifier 'up'
    wait 1
}

program headed {
    clock 8.mhz() 3 // error@+0: expected the end of the header line, found integer literal
    wait 1
}

program after {
    wait 1
}
