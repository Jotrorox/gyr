// mote: check --programs
// Expressions: variables, shifts, compound assignment, parentheses,
// an if / else if chain; several statements on a line with ';'.
program bits {
    in word: u32 shift right 32
    out pins: 4 pins
    out back: u32
    let x = word.next(4)
    let y = (x << 1) | 1
    y >>= 2; y += x & 3
    if y == 0 {
        pins = ~x
    } else if y != 1 {
        pins = -y
    } else {
        back.push(y)
    }
    loop { pins = x; wait 3 }
}

program raw {
    out p: 1 pin
    asm {
        set pins, 1 [3]
        set pins, 0
    }
}
