// mote: check --programs
// A wait on a pin level watches one pin.
program p {
    in bus: 4 pins
    loop {
        wait bus == 1 // error@+0: a wait on a pin level needs a group of one pin; 'bus' has 4
    }
}
