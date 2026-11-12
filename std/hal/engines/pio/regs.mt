// The registers the runtime (hal.mt) writes, chosen by the block B and the
// machine M, value generics: each instance folds to the one register
// (docs/program.md §14). PIO0, PIO1 and PIO2 are the manifest's blocks of
// model "pio"; IO bank function 6 + B gives a pin to block B, through
// hal.gpio's function(). PIO0 and PIO1 are named as the RP2040 and the
// RP2350 both name them (regs.mt); PIO2, the RP2350's alone, through its
// manifest's pio2_* hooks (docs/program.md §14.5).
// Generated (nested ifs, not &&, so that constant folding sees through
// them; no loops where a constant should fold).

use hal.gpio

fn clkdiv_w<B: u32, M: u32>(v: u32) {
    if B == 0 {
        if M == 0 {
            PIO0_SM0_CLKDIV = v
        } else if M == 1 {
            PIO0_SM1_CLKDIV = v
        } else if M == 2 {
            PIO0_SM2_CLKDIV = v
        } else if M == 3 {
            PIO0_SM3_CLKDIV = v
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_SM0_CLKDIV = v
        } else if M == 1 {
            PIO1_SM1_CLKDIV = v
        } else if M == 2 {
            PIO1_SM2_CLKDIV = v
        } else if M == 3 {
            PIO1_SM3_CLKDIV = v
        }
    } else if B == 2 {
        pio2_sm<M>(0, v)
    }
}

fn execctrl_w<B: u32, M: u32>(v: u32) {
    if B == 0 {
        if M == 0 {
            PIO0_SM0_EXECCTRL = v
        } else if M == 1 {
            PIO0_SM1_EXECCTRL = v
        } else if M == 2 {
            PIO0_SM2_EXECCTRL = v
        } else if M == 3 {
            PIO0_SM3_EXECCTRL = v
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_SM0_EXECCTRL = v
        } else if M == 1 {
            PIO1_SM1_EXECCTRL = v
        } else if M == 2 {
            PIO1_SM2_EXECCTRL = v
        } else if M == 3 {
            PIO1_SM3_EXECCTRL = v
        }
    } else if B == 2 {
        pio2_sm<M>(1, v)
    }
}

fn shiftctrl_w<B: u32, M: u32>(v: u32) {
    if B == 0 {
        if M == 0 {
            PIO0_SM0_SHIFTCTRL = v
        } else if M == 1 {
            PIO0_SM1_SHIFTCTRL = v
        } else if M == 2 {
            PIO0_SM2_SHIFTCTRL = v
        } else if M == 3 {
            PIO0_SM3_SHIFTCTRL = v
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_SM0_SHIFTCTRL = v
        } else if M == 1 {
            PIO1_SM1_SHIFTCTRL = v
        } else if M == 2 {
            PIO1_SM2_SHIFTCTRL = v
        } else if M == 3 {
            PIO1_SM3_SHIFTCTRL = v
        }
    } else if B == 2 {
        pio2_sm<M>(2, v)
    }
}

fn pinctrl_w<B: u32, M: u32>(v: u32) {
    if B == 0 {
        if M == 0 {
            PIO0_SM0_PINCTRL = v
        } else if M == 1 {
            PIO0_SM1_PINCTRL = v
        } else if M == 2 {
            PIO0_SM2_PINCTRL = v
        } else if M == 3 {
            PIO0_SM3_PINCTRL = v
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_SM0_PINCTRL = v
        } else if M == 1 {
            PIO1_SM1_PINCTRL = v
        } else if M == 2 {
            PIO1_SM2_PINCTRL = v
        } else if M == 3 {
            PIO1_SM3_PINCTRL = v
        }
    } else if B == 2 {
        pio2_sm<M>(3, v)
    }
}

fn instr_w<B: u32, M: u32>(v: u32) {
    if B == 0 {
        if M == 0 {
            PIO0_SM0_INSTR = v
        } else if M == 1 {
            PIO0_SM1_INSTR = v
        } else if M == 2 {
            PIO0_SM2_INSTR = v
        } else if M == 3 {
            PIO0_SM3_INSTR = v
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_SM0_INSTR = v
        } else if M == 1 {
            PIO1_SM1_INSTR = v
        } else if M == 2 {
            PIO1_SM2_INSTR = v
        } else if M == 3 {
            PIO1_SM3_INSTR = v
        }
    } else if B == 2 {
        pio2_sm<M>(4, v)
    }
}

fn txf_w<B: u32, M: u32>(v: u32) {
    if B == 0 {
        if M == 0 {
            PIO0_TXF0 = v
        } else if M == 1 {
            PIO0_TXF1 = v
        } else if M == 2 {
            PIO0_TXF2 = v
        } else if M == 3 {
            PIO0_TXF3 = v
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_TXF0 = v
        } else if M == 1 {
            PIO1_TXF1 = v
        } else if M == 2 {
            PIO1_TXF2 = v
        } else if M == 3 {
            PIO1_TXF3 = v
        }
    } else if B == 2 {
        pio2_txf<M>(v)
    }
}

fn rxf_r<B: u32, M: u32>() -> u32 {
    var v: u32 = 0
    if B == 0 {
        if M == 0 {
            v = PIO0_RXF0
        } else if M == 1 {
            v = PIO0_RXF1
        } else if M == 2 {
            v = PIO0_RXF2
        } else if M == 3 {
            v = PIO0_RXF3
        }
    } else if B == 1 {
        if M == 0 {
            v = PIO1_RXF0
        } else if M == 1 {
            v = PIO1_RXF1
        } else if M == 2 {
            v = PIO1_RXF2
        } else if M == 3 {
            v = PIO1_RXF3
        }
    } else if B == 2 {
        v = pio2_rxf<M>()
    }
    v
}

// INSTR_MEM[a] = w of PIO0 and of PIO1. The words stay in the program's
// Image, the flash constant mote size lists (docs/program.md §12.6), and
// load copies them through this.
fn imem0(a: u32, w: u32) {
    if a == 0 {
        PIO0_INSTR_MEM0 = w
    } else if a == 1 {
        PIO0_INSTR_MEM1 = w
    } else if a == 2 {
        PIO0_INSTR_MEM2 = w
    } else if a == 3 {
        PIO0_INSTR_MEM3 = w
    } else if a == 4 {
        PIO0_INSTR_MEM4 = w
    } else if a == 5 {
        PIO0_INSTR_MEM5 = w
    } else if a == 6 {
        PIO0_INSTR_MEM6 = w
    } else if a == 7 {
        PIO0_INSTR_MEM7 = w
    } else if a == 8 {
        PIO0_INSTR_MEM8 = w
    } else if a == 9 {
        PIO0_INSTR_MEM9 = w
    } else if a == 10 {
        PIO0_INSTR_MEM10 = w
    } else if a == 11 {
        PIO0_INSTR_MEM11 = w
    } else if a == 12 {
        PIO0_INSTR_MEM12 = w
    } else if a == 13 {
        PIO0_INSTR_MEM13 = w
    } else if a == 14 {
        PIO0_INSTR_MEM14 = w
    } else if a == 15 {
        PIO0_INSTR_MEM15 = w
    } else if a == 16 {
        PIO0_INSTR_MEM16 = w
    } else if a == 17 {
        PIO0_INSTR_MEM17 = w
    } else if a == 18 {
        PIO0_INSTR_MEM18 = w
    } else if a == 19 {
        PIO0_INSTR_MEM19 = w
    } else if a == 20 {
        PIO0_INSTR_MEM20 = w
    } else if a == 21 {
        PIO0_INSTR_MEM21 = w
    } else if a == 22 {
        PIO0_INSTR_MEM22 = w
    } else if a == 23 {
        PIO0_INSTR_MEM23 = w
    } else if a == 24 {
        PIO0_INSTR_MEM24 = w
    } else if a == 25 {
        PIO0_INSTR_MEM25 = w
    } else if a == 26 {
        PIO0_INSTR_MEM26 = w
    } else if a == 27 {
        PIO0_INSTR_MEM27 = w
    } else if a == 28 {
        PIO0_INSTR_MEM28 = w
    } else if a == 29 {
        PIO0_INSTR_MEM29 = w
    } else if a == 30 {
        PIO0_INSTR_MEM30 = w
    } else if a == 31 {
        PIO0_INSTR_MEM31 = w
    }
}

fn imem1(a: u32, w: u32) {
    if a == 0 {
        PIO1_INSTR_MEM0 = w
    } else if a == 1 {
        PIO1_INSTR_MEM1 = w
    } else if a == 2 {
        PIO1_INSTR_MEM2 = w
    } else if a == 3 {
        PIO1_INSTR_MEM3 = w
    } else if a == 4 {
        PIO1_INSTR_MEM4 = w
    } else if a == 5 {
        PIO1_INSTR_MEM5 = w
    } else if a == 6 {
        PIO1_INSTR_MEM6 = w
    } else if a == 7 {
        PIO1_INSTR_MEM7 = w
    } else if a == 8 {
        PIO1_INSTR_MEM8 = w
    } else if a == 9 {
        PIO1_INSTR_MEM9 = w
    } else if a == 10 {
        PIO1_INSTR_MEM10 = w
    } else if a == 11 {
        PIO1_INSTR_MEM11 = w
    } else if a == 12 {
        PIO1_INSTR_MEM12 = w
    } else if a == 13 {
        PIO1_INSTR_MEM13 = w
    } else if a == 14 {
        PIO1_INSTR_MEM14 = w
    } else if a == 15 {
        PIO1_INSTR_MEM15 = w
    } else if a == 16 {
        PIO1_INSTR_MEM16 = w
    } else if a == 17 {
        PIO1_INSTR_MEM17 = w
    } else if a == 18 {
        PIO1_INSTR_MEM18 = w
    } else if a == 19 {
        PIO1_INSTR_MEM19 = w
    } else if a == 20 {
        PIO1_INSTR_MEM20 = w
    } else if a == 21 {
        PIO1_INSTR_MEM21 = w
    } else if a == 22 {
        PIO1_INSTR_MEM22 = w
    } else if a == 23 {
        PIO1_INSTR_MEM23 = w
    } else if a == 24 {
        PIO1_INSTR_MEM24 = w
    } else if a == 25 {
        PIO1_INSTR_MEM25 = w
    } else if a == 26 {
        PIO1_INSTR_MEM26 = w
    } else if a == 27 {
        PIO1_INSTR_MEM27 = w
    } else if a == 28 {
        PIO1_INSTR_MEM28 = w
    } else if a == 29 {
        PIO1_INSTR_MEM29 = w
    } else if a == 30 {
        PIO1_INSTR_MEM30 = w
    } else if a == 31 {
        PIO1_INSTR_MEM31 = w
    }
}

// Group G's pins given to block B (function 6 + B), outputs, low: by
// forced `set pins, 0` and `set pindirs` with SET_BASE at them, five at a
// time. Unrolled, so a constant pin folds.
fn group<B: u32, M: u32, G: u32>(img: &Image, pins: u32, more: u32) {
    if (img.drive as u32 >> G) & 1 == 0 {
        // a group the program reads: on a part whose pads start isolated
        // (PAD_ISO, the RP2350) its pads too, input on, the isolation off,
        // through the block's function (an input reaches every function)
        let c = img.counts[G] as u32
        if PAD_ISO {
            if c > 0 {
                let at = pin(pins, more, G)
                if c > 0 {
                    gpio.function((at + 0) as u8, 6 + B)
                }
                if c > 1 {
                    gpio.function((at + 1) as u8, 6 + B)
                }
                if c > 2 {
                    gpio.function((at + 2) as u8, 6 + B)
                }
                if c > 3 {
                    gpio.function((at + 3) as u8, 6 + B)
                }
                if c > 4 {
                    gpio.function((at + 4) as u8, 6 + B)
                }
                if c > 5 {
                    gpio.function((at + 5) as u8, 6 + B)
                }
                if c > 6 {
                    gpio.function((at + 6) as u8, 6 + B)
                }
                if c > 7 {
                    gpio.function((at + 7) as u8, 6 + B)
                }
                if c > 8 {
                    gpio.function((at + 8) as u8, 6 + B)
                }
                if c > 9 {
                    gpio.function((at + 9) as u8, 6 + B)
                }
                if c > 10 {
                    gpio.function((at + 10) as u8, 6 + B)
                }
                if c > 11 {
                    gpio.function((at + 11) as u8, 6 + B)
                }
                if c > 12 {
                    gpio.function((at + 12) as u8, 6 + B)
                }
                if c > 13 {
                    gpio.function((at + 13) as u8, 6 + B)
                }
                if c > 14 {
                    gpio.function((at + 14) as u8, 6 + B)
                }
                if c > 15 {
                    gpio.function((at + 15) as u8, 6 + B)
                }
                if c > 16 {
                    gpio.function((at + 16) as u8, 6 + B)
                }
                if c > 17 {
                    gpio.function((at + 17) as u8, 6 + B)
                }
                if c > 18 {
                    gpio.function((at + 18) as u8, 6 + B)
                }
                if c > 19 {
                    gpio.function((at + 19) as u8, 6 + B)
                }
                if c > 20 {
                    gpio.function((at + 20) as u8, 6 + B)
                }
                if c > 21 {
                    gpio.function((at + 21) as u8, 6 + B)
                }
                if c > 22 {
                    gpio.function((at + 22) as u8, 6 + B)
                }
                if c > 23 {
                    gpio.function((at + 23) as u8, 6 + B)
                }
                if c > 24 {
                    gpio.function((at + 24) as u8, 6 + B)
                }
                if c > 25 {
                    gpio.function((at + 25) as u8, 6 + B)
                }
                if c > 26 {
                    gpio.function((at + 26) as u8, 6 + B)
                }
                if c > 27 {
                    gpio.function((at + 27) as u8, 6 + B)
                }
                if c > 28 {
                    gpio.function((at + 28) as u8, 6 + B)
                }
                if c > 29 {
                    gpio.function((at + 29) as u8, 6 + B)
                }
                if c > 30 {
                    gpio.function((at + 30) as u8, 6 + B)
                }
                if c > 31 {
                    gpio.function((at + 31) as u8, 6 + B)
                }
            }
        }
        return
    }
    let base = pin(pins, more, G)
    let n = img.counts[G] as u32
    if n > 0 {
        gpio.function((base + 0) as u8, 6 + B)
    }
    if n > 1 {
        gpio.function((base + 1) as u8, 6 + B)
    }
    if n > 2 {
        gpio.function((base + 2) as u8, 6 + B)
    }
    if n > 3 {
        gpio.function((base + 3) as u8, 6 + B)
    }
    if n > 4 {
        gpio.function((base + 4) as u8, 6 + B)
    }
    if n > 5 {
        gpio.function((base + 5) as u8, 6 + B)
    }
    if n > 6 {
        gpio.function((base + 6) as u8, 6 + B)
    }
    if n > 7 {
        gpio.function((base + 7) as u8, 6 + B)
    }
    if n > 8 {
        gpio.function((base + 8) as u8, 6 + B)
    }
    if n > 9 {
        gpio.function((base + 9) as u8, 6 + B)
    }
    if n > 10 {
        gpio.function((base + 10) as u8, 6 + B)
    }
    if n > 11 {
        gpio.function((base + 11) as u8, 6 + B)
    }
    if n > 12 {
        gpio.function((base + 12) as u8, 6 + B)
    }
    if n > 13 {
        gpio.function((base + 13) as u8, 6 + B)
    }
    if n > 14 {
        gpio.function((base + 14) as u8, 6 + B)
    }
    if n > 15 {
        gpio.function((base + 15) as u8, 6 + B)
    }
    if n > 16 {
        gpio.function((base + 16) as u8, 6 + B)
    }
    if n > 17 {
        gpio.function((base + 17) as u8, 6 + B)
    }
    if n > 18 {
        gpio.function((base + 18) as u8, 6 + B)
    }
    if n > 19 {
        gpio.function((base + 19) as u8, 6 + B)
    }
    if n > 20 {
        gpio.function((base + 20) as u8, 6 + B)
    }
    if n > 21 {
        gpio.function((base + 21) as u8, 6 + B)
    }
    if n > 22 {
        gpio.function((base + 22) as u8, 6 + B)
    }
    if n > 23 {
        gpio.function((base + 23) as u8, 6 + B)
    }
    if n > 24 {
        gpio.function((base + 24) as u8, 6 + B)
    }
    if n > 25 {
        gpio.function((base + 25) as u8, 6 + B)
    }
    if n > 26 {
        gpio.function((base + 26) as u8, 6 + B)
    }
    if n > 27 {
        gpio.function((base + 27) as u8, 6 + B)
    }
    if n > 28 {
        gpio.function((base + 28) as u8, 6 + B)
    }
    if n > 29 {
        gpio.function((base + 29) as u8, 6 + B)
    }
    if n > 30 {
        gpio.function((base + 30) as u8, 6 + B)
    }
    if n > 31 {
        gpio.function((base + 31) as u8, 6 + B)
    }
    if n > 0 {
        let k = if n - 0 > 5 { 5 } else { n - 0 }
        pinctrl_w<B, M>(k << 26 | (base + 0) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
    if n > 5 {
        let k = if n - 5 > 5 { 5 } else { n - 5 }
        pinctrl_w<B, M>(k << 26 | (base + 5) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
    if n > 10 {
        let k = if n - 10 > 5 { 5 } else { n - 10 }
        pinctrl_w<B, M>(k << 26 | (base + 10) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
    if n > 15 {
        let k = if n - 15 > 5 { 5 } else { n - 15 }
        pinctrl_w<B, M>(k << 26 | (base + 15) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
    if n > 20 {
        let k = if n - 20 > 5 { 5 } else { n - 20 }
        pinctrl_w<B, M>(k << 26 | (base + 20) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
    if n > 25 {
        let k = if n - 25 > 5 { 5 } else { n - 25 }
        pinctrl_w<B, M>(k << 26 | (base + 25) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
    if n > 30 {
        let k = if n - 30 > 5 { 5 } else { n - 30 }
        pinctrl_w<B, M>(k << 26 | (base + 30) << 5)
        instr_w<B, M>(0xE000)
        instr_w<B, M>(0xE080 | (((1 as u32) << k) - 1))
    }
}

// Turns on machine M's TX-not-full / RX-not-empty source, or flag n's, in
// block B's IRQ0_INTE: one store to its set alias (docs/thumb.md §6.4).
fn txnfull_on<B: u32, M: u32>() {
    if B == 0 {
        if M == 0 {
            PIO0_IRQ0_INTE.sm0_txnfull = 1
        } else if M == 1 {
            PIO0_IRQ0_INTE.sm1_txnfull = 1
        } else if M == 2 {
            PIO0_IRQ0_INTE.sm2_txnfull = 1
        } else if M == 3 {
            PIO0_IRQ0_INTE.sm3_txnfull = 1
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_IRQ0_INTE.sm0_txnfull = 1
        } else if M == 1 {
            PIO1_IRQ0_INTE.sm1_txnfull = 1
        } else if M == 2 {
            PIO1_IRQ0_INTE.sm2_txnfull = 1
        } else if M == 3 {
            PIO1_IRQ0_INTE.sm3_txnfull = 1
        }
    } else if B == 2 {
        pio2_inte_on(4 + M)
    }
}

fn rxnempty_on<B: u32, M: u32>() {
    if B == 0 {
        if M == 0 {
            PIO0_IRQ0_INTE.sm0_rxnempty = 1
        } else if M == 1 {
            PIO0_IRQ0_INTE.sm1_rxnempty = 1
        } else if M == 2 {
            PIO0_IRQ0_INTE.sm2_rxnempty = 1
        } else if M == 3 {
            PIO0_IRQ0_INTE.sm3_rxnempty = 1
        }
    } else if B == 1 {
        if M == 0 {
            PIO1_IRQ0_INTE.sm0_rxnempty = 1
        } else if M == 1 {
            PIO1_IRQ0_INTE.sm1_rxnempty = 1
        } else if M == 2 {
            PIO1_IRQ0_INTE.sm2_rxnempty = 1
        } else if M == 3 {
            PIO1_IRQ0_INTE.sm3_rxnempty = 1
        }
    } else if B == 2 {
        pio2_inte_on(M)
    }
}

fn flag_on<B: u32>(n: u8) {
    if B == 0 {
        if n == 0 {
            PIO0_IRQ0_INTE.sm0 = 1
        } else if n == 1 {
            PIO0_IRQ0_INTE.sm1 = 1
        } else if n == 2 {
            PIO0_IRQ0_INTE.sm2 = 1
        } else if n == 3 {
            PIO0_IRQ0_INTE.sm3 = 1
        }
    } else if B == 1 {
        if n == 0 {
            PIO1_IRQ0_INTE.sm0 = 1
        } else if n == 1 {
            PIO1_IRQ0_INTE.sm1 = 1
        } else if n == 2 {
            PIO1_IRQ0_INTE.sm2 = 1
        } else if n == 3 {
            PIO1_IRQ0_INTE.sm3 = 1
        }
    } else if B == 2 {
        pio2_inte_on(8 + n as u32)
    }
}
