// mote: test
// What a #[test] function may be (docs/tools.md §2.1): a plain fn that
// takes nothing and returns nothing, or one that takes the bus it talks to
// as `bus: &mut B` with B: I2cBus and names its MockI2c's script. Each
// error is reported before anything is built.
use hal.traits.I2cBus

#[test]
async fn later() {} // error@+0: #[test] fn later is async: a test is a plain fn, which calls async code with .block()

#[test]
fn value() -> u8 { 1 } // error@+0: #[test] fn value returns a value: a test returns nothing and fails by assert(c) or a trap

#[test]
fn two(a: u8, b: u8) {} // error@+0: a #[test] fn takes nothing, or the bus it talks to as `bus: &mut B` with <B: I2cBus>; the harness passes a MockI2c

#[test]
fn by_ref<B: I2cBus>(bus: &B) {} // error@+0: a #[test] fn takes nothing, or the bus it talks to as `bus: &mut B` with <B: I2cBus>; the harness passes a MockI2c

#[test] // error@+0: #[test] fn no_script takes a bus, so its attribute names the MockI2c's script: #[test(i2c = SCRIPT)]
fn no_script<B: I2cBus>(bus: &mut B) {}

#[test(i2c = X)] // error@+0: #[test] takes an argument only for a test that takes a bus: #[test(i2c = SCRIPT)] with a parameter `bus: &mut B`, B: I2cBus
fn plain() {}

#[test]
fn generic<T>() {} // error@+0: #[test] fn generic is generic, and takes no bus to bind it to

#[test] // error@+0: #[test] marks a fn
const C: u8 = 1
