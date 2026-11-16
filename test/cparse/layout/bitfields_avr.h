// mote: cparse --abi avr
// Bit-field placement on avr-gcc: every unit is byte-aligned, so a field moves only when it would not fit its type.
#include "inc/bitfields.h"
