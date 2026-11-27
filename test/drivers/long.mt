// mote: size --driver long
// A package's mote.toml whose strings do not fit their fields: each is an
// error naming the field's length (docs/drivers.md §1), never cut short.
// error@5: [package] version is longer than 31 bytes
// error@7: [package] requires entry 'hal.I2cBus | yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy' is longer than 95 bytes
// error@11: [size] pppppppppppppppppppppppppppppppppppppppp: a part's name is longer than 39 bytes
// error@14: [hardware] tested_on entry 'qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq' is longer than 39 bytes
use long

fn main() -> never { loop {} }
