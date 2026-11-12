// mote: check
// A pin group has 1 to 32 pins.
program p {
    out data: 0 pins // error@+0: a pin group has 1 to 32 pins
    loop { wait 1 }
}
