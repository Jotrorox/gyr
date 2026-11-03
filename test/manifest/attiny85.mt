// mote: check --std ../../std --target attiny85 --manifest
// The ATtiny85 device table: PORTB is in sbi/cbi reach, TCCR0A only in
// in/out reach; PCINT0 senses any change and INT0 also edges and levels.
