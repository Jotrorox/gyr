// mote: check --target rp2040
// Bodies the PIO engine cannot lower (docs/program.md §11): an
// expression no instruction computes, a third scratch register, a
// condition no jump tests, and a second forever loop whose jump back has
// no cycle to take.
program adder {
    in tx: u8
    out p: 1 pin
    let x = tx.next(4)
    let y = x + 1 // error@+0: the PIO engine cannot compute this in one cycle: an instruction moves a variable (x = y), inverts it (~y), takes a stream's next bits or sets 0 to 31; it has no adder and no shifter
    loop { p = y }
}

program regs {
    in tx: u8
    out p: 1 pin
    loop {
        let a = tx.next(2)
        let b = tx.next(2)
        loop 3 { // error@+0: program 'regs' needs a third scratch register here; the PIO engine has two: X 'a', Y 'b'
            p = a
        }
    }
}

program cond {
    in tx: u8
    out p: 1 pin
    loop {
        let a = tx.next(2)
        if a == a { // error@+0: the PIO engine cannot jump on this: an if tests a pin (if clk, if !clk, if clk == 1), a variable against 0 (if x, if x == 0) or two variables (if x == y)
            p = 1
        }
    }
}

program loops {
    in sel: 1 pin
    out p: 1 pin
    if sel {
        loop { p = 1; wait 1; p = 0 } // error@+0: program 'loops' has a second forever loop; the PIO engine wraps one for free, and this one's jump back needs a cycle of a wait at its end
    } else {
        loop { p = 1; p = 0 }
    }
}
