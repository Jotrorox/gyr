// mote: check --programs
// rx.mt's receiver at 9600 baud: the edge comes 2291 cycles before its first
// sample, too soon to poll from Timer1 (twice the poll of 1400), so it runs
// as a burst (docs/program.md §17.11), spinning on the pin with interrupts
// masked; rx9600.run.sim feeds PB0 and reads the bytes from RX.
program uart_rx {
    clock 76_800.hz()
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
