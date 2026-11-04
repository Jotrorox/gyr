// mote: ir
// The pass names a machine's poll function F.poll. Module blink, loaded
// through lib, has a function poll, so blink.poll is taken: the name
// clash is refused rather than producing two functions of one name.
use lib

// error@+1: async lowering names a function or static 'blink.poll', which the program already has
async fn blink() {}

async fn main() {
    await blink()
    lib.go()
}
