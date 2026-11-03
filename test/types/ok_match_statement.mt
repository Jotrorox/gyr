// mote: check
// A match in statement position with unit arms.
enum Cmd { Start, Stop }
static var running: bool = false
fn run(c: Cmd) {
    match c {
        Cmd.Start => { running = true }
        Cmd.Stop => { running = false }
    }
}
