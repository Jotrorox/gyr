// mote: check --target rp2040
// pioasm the engine refuses, each error at the asm block's token
// (docs/program.md §13).
program a1 {
    out p: 1 pin
    asm {
        set pins, 1
        jump 0 // error@+0: 'jump' is not a pioasm instruction: one of jmp, wait, in, out, push, pull, mov, irq, set, nop
    }
}

program a2 {
    out p: 1 pin
    asm {
        in pindirs, 1 // error@+0: 'pindirs' is not a source of 'in': one of pins, x, y, null, isr, osr
    }
}

program a3 {
    out p: 1 pin
    asm {
    top:
        jmp nowhere // error@+0: no label 'nowhere' in this asm block
    }
}

program a4 {
    out p: 1 pin
    asm {
        .side_set 1
        set pins, 1 side 1 [16] // error@+0: the delay is 0 to 15, not 16
    }
}

program a5 {
    out p: 1 pin
    asm {
        .side_set 1
        set pins, 1 // error@+0: this instruction needs 'side N': the .side_set is not opt
    }
}

program a6 {
    out p: 1 pin
    asm {
        set pins, 32 // error@+0: a set's value is 0 to 31, not 32
    }
}

program a7 {
    out p: 1 pin
    asm {
        set pins, 1 side 0 // error@+0: 'side' needs a .side_set directive before the first instruction
    }
}

program a8 {
    out p: 1 pin
    asm {
        .define N 3
        .define N 4 // error@+0: 'N' is defined twice
        set pins, N
    }
}

program a9 {
    out p: 1 pin
    asm {
        set pins, M // error@+0: 'M' is not defined: a value is a number, a .define'd name or an expression of them
    }
}

program a10 {
    out p: 1 pin
    asm {
        push iffull ifempty // error@+0: 'ifempty' belongs to pull; push takes iffull
    }
}

program a11 {
    out p: 1 pin
    asm {
        set pins, 1 nop // error@+0: expected the end of the line, found 'nop'
    }
}
