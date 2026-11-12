// mote: check --programs
// A 4800-baud UART receiver on the cpu engine in isr mode (docs/program.md
// §17.11): the start bit's edge polled from Timer1's compare A every 1400
// cycles (two round trips, more than a quarter of the 1.5 bits to the
// first sample), each bit sampled near its middle (the region's timeline
// half a poll earlier than the edge was seen). At 9600 baud the edge
// would come too close to its first sample to poll: rx9600.mt runs as a
// burst. main keeps the bytes it pops in RX; rx.run.sim feeds PB0.
program uart_rx {
    clock 38_400.hz()
    in line: 1 pin
    out data: u8 shift right 8
    loop {
        wait line == 0
        wait 10
        loop 8 {
            data.push(line)
            wait 6
        }
        wait line == 1
    }
}

static var RX: [u8; 4] = [0; 4]

async fn main() {
    let rx = uart_rx.load(line = PB0).start()
    var i: usize = 0
    loop {
        let c = await rx.data.pop()
        RX[i & 3] = c
        i += 1
    }
}
