// mote: check --programs --target rp2040
// The sequence grammar's statements on the PIO engine (docs/program.md
// §11), each program with its cycles worked out against the cost model.

// Two constant groups: SET drives `a`, side-set (one bit and its enable)
// drives `b`, which leaves 3 delay bits (7 at most). `wait 40` after
// `a = 1`: 7 on the set; the 33 left are more than two nops of 8, so a
// counted loop on the free X, `set x, 3` (1) and 4 passes of `jmp x--,
// self [7]` (32). `wait 100`: 7 on `b = 1`'s nop, then `set x, 10 [4]`
// (5) and 11 passes of 8 (88). 147 cycles a pass: a rises at 0, b at 41,
// a falls at 142, b at 143 (test/sim/pio/timing.sh measures steps.mt).
program steps {
    out a: 1 pin
    out b: 1 pin
    loop {
        a = 1
        wait 40
        b = 1
        wait 100
        a = 0
        b = 0
        wait 3
    }
}

// Variables: X and Y; `x -= 1` is `jmp x--` to the next word; `if x`
// is `jmp !x` to the else branch, `if x == y` is `jmp x!=y` past the
// branch. Each if is its jump, the branch, and one cycle to join (`2 +
// branch`): the jump past the taken branch for the one that falls
// through, a delay on the taken branch's last word (or a nop).
program vars {
    in tx: u32 shift right 32
    out q: 4 pins
    let x = tx.next(4)
    loop {
        let y = tx.next(4)
        q = ~x
        x -= 1
        if x {
            q = y
        } else {
            q = 0
        }
        if x == y {
            q = 15
            wait 2
        }
    }
}

// Constants an instruction cannot hold go in a register set at load:
// a push of 5 (`in x, 3` with X = 5) and of 1000 (`in y, 16`).
program consts {
    out rx: u32
    loop {
        rx.push(5, 3)
        rx.push(1000, 16)
        rx.push(0, 1)
    }
}

// A loop of 100 is `mov x, y` from Y = 99, set at load. The body runs
// once, then stays on a jump to itself.
program once {
    out p: 1 pin
    loop 100 {
        p = 1
        p = 0
    }
    irq set 1
    irq wait 2
    wait irq 3
    irq clear 3
}

// A wait on a pin outside the input group (din, which push reads) is a
// WAIT GPIO, given the group's pin at load (`word 0 waits on clk`).
program sampler {
    in clk: 1 pin
    in din: 1 pin
    out rx: u8 shift left 8
    loop {
        wait clk == 1
        rx.push(din)
        wait clk == 0
    }
}
