// mote: check --target rp2040
// The machine clock comes from clk_sys (125 MHz) through a 16.8
// divider: a clock the divider cannot make within 0.1 % is refused,
// naming the nearest it can, and one above clk_sys too (docs/program.md
// §12.2). 90 MHz is 125 / 1.3889: 356/256 makes 89.89 MHz, 0.12 % off.
program fast { // error@+0: program 'fast''s clock of 90000000 Hz is not a divisor the PIO makes from clk_sys (125000000 Hz) within 0.1 %: the nearest is 89887640 Hz (divisor 1 + 100/256)
    clock 90.mhz()
    out p: 1 pin
    loop { p = 1; p = 0 }
}

program faster { // error@+0: program 'faster''s clock of 200000000 Hz is outside what a PIO state machine's divider makes from clk_sys (125000000 Hz): 1907 Hz to 125000000 Hz
    clock 200.mhz()
    out p: 1 pin
    loop { p = 1; p = 0 }
}
