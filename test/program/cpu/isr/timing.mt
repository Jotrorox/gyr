// mote: timing
// uart_tx.mt in mote timing (docs/stack.md §11): the contract of its steps,
// why it runs in isr mode, and its jitter from the image's other interrupts.
// A 9600-baud UART transmitter on the cpu engine, in isr mode by the rule
// (docs/program.md §17.11): its pin events are 8 program cycles apart, 1666
// core cycles at 16 MHz, over the ATmega328P's minimum. Every bit is a
// step of Timer1's compare A; between them the core sleeps and the blink
// task runs. The word is the byte shifted left once: its bit 0 is the start
// bit. test/program/cpu/isr.sh runs it: the text decoded, the core asleep,
// every edge within the tolerance of its ideal time.
use hal.{gpio, timer}

program uart_tx {
    clock 76_800.hz()
    out line: 1 pin
    in data: u16 shift right 9
    line = 1
    loop {
        line = data.next()
        wait 6
        loop 8 {
            line = data.next()
            wait 6
        }
        line = 1
        wait 7
    }
}

async fn blink(led: gpio.Output) {
    loop {
        led.toggle()
        await timer.after(1.ms())
    }
}

async fn main() {
    let tx = uart_tx.load(line = PB1).start()
    spawn blink(gpio.pin(PB5).output())
    await timer.after(2.ms())
    for c in "Mote at 9600 baud\n" {
        await tx.data.push((c as u16) << 1)
    }
    loop {
        await timer.after(1000.ms())
    }
}
