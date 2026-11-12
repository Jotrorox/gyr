// mote: check --programs --target rp2040
// The escape hatch, `program NAME { asm { pioasm } }` (docs/program.md
// §13). ws2812_sdk is pico-sdk's ws2812.pio verbatim (its comments as
// `;` comments), T1 = 2, T2 = 5, T3 = 3, side-set 1. Its words, worked
// out by hand from the RP2040 datasheet §3.4 (instruction bits 15:13,
// delay/side-set 12:8 with the side-set bit on top and 4 delay bits):
//
//   out x, 1 side 0 [2]     011 0 0010 001 00001 = 0x6221
//   jmp !x, 3 side 1 [1]    000 1 0001 001 00011 = 0x1123  (do_zero = 3)
//   jmp 0 side 1 [4]        000 1 0100 000 00000 = 0x1400  (bitloop = 0)
//   nop side 0 [4]          101 0 0100 010 00 010 = 0xa442 (mov y, y)
//
// test/sim/pio/ws2812_sdk.sim runs these four words (250 / 875 ns highs:
// the concept's WS2812 body is test/program/ws2812.mt, 375 / 875 ns).
program ws2812_sdk {
    clock 8.mhz()
    out data: 1 pin
    in  tx: u32 shift left 24
    asm {
        .program ws2812
        .side_set 1

        .define public T1 2
        .define public T2 5
        .define public T3 3

        .wrap_target
        bitloop:
            out x, 1       side 0 [T3 - 1] ; Side-set still takes place when instruction stalls
            jmp !x do_zero side 1 [T1 - 1] ; Branch on the bit we shifted out. Positive pulse
        do_one:
            jmp  bitloop   side 1 [T2 - 1] ; Continue driving high, for a long pulse
        do_zero:
            nop            side 0 [T2 - 1] ; Or drive low, for a short pulse
        .wrap
    }
}

// Every instruction and operand form, an optional side-set on pin
// directions, .origin and .word, and values computed from .define's.
program every {
    out bus: 4 pins
    in sense: 1 pin
    asm {
        .side_set 2 opt pindirs
        .origin 4
        .define BASE (1 << 2) + 1
        .define public N BASE * 2 - 3
    top:
        jmp top
        jmp !x, top side 3
        jmp x--, last [1]
        jmp !y top
        jmp y-- top
        jmp x!=y, top
        jmp pin, top
        jmp !osre, top
        wait 1 gpio 5
        wait 0 pin, 1
        wait irq 2 rel
        in pins, 32
        in osr, N
        out pindirs, 4
        out pc, 5
        out exec, 16
        push iffull noblock
        pull ifempty block
        mov x, ~y
        mov osr, ::isr
        mov pins, !null
        mov exec, status
        irq wait 3 rel
        irq clear 7
        set pindirs, BASE
        set y, 31 side 1 [3]
        .word 0x1234 + 1
    public last:
        nop [3]
    }
}

// shifts.mt's asm body.
program raw {
    out p: 1 pin
    asm {
        set pins, 1 [3]
        set pins, 0
    }
}

// Placed in declaration order (docs/program.md §12.4): ws2812_sdk at
// PIO0's slots 0..3, every at its .origin, 4..31, which fills PIO0, and
// raw on PIO1. every is loaded and never started.
fn main() -> never {
    let s = ws2812_sdk.load(data = GPIO16).start()
    let e = every.load(bus = GPIO6, sense = GPIO10)
    let r = raw.load(p = GPIO17).start()
    loop {}
}
