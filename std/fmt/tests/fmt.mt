// std.fmt under `mote test` (docs/tools.md §2): a log call sends its ID,
// low byte first, then each argument in wire layout, to any UartTx; here a
// sink that keeps the bytes.
use fmt

struct Sink { bytes: [u8; 16], n: usize }

async fn write(s: &mut Sink, b: u8) {
    s.bytes[s.n] = b
    s.n = s.n + 1
}

fn sink() -> Sink { Sink { bytes: [0; 16], n: 0 } }

#[test]
fn record_without_arguments() {
    var log = fmt.logger(sink())
    log.info("hello")
    let s = fmt.close(log)
    assert(s.n == 2 && s.bytes[0] == 1 && s.bytes[1] == 0)
}

#[test]
fn arguments_in_wire_layout() {
    var log = fmt.logger(sink())
    let count: u16 = 0x1234
    let delta: i8 = -5
    log.warn("count = {} delta {} ok {}", count, delta, true)
    let s = fmt.close(log)
    assert(s.n == 6)
    assert(s.bytes[2] == 0x34 && s.bytes[3] == 0x12 && s.bytes[4] == 0xFB && s.bytes[5] == 1)
}

#[test]
fn each_call_has_its_own_id() {
    var log = fmt.logger(sink())
    log.debug("a")
    log.debug("b")
    let s = fmt.close(log)
    assert(s.n == 4 && s.bytes[0] != s.bytes[2])
}
