// mote: check --cores
// UART0 is core 1's: core 1's executor echoes what arrives on GPIO1 back
// on GPIO0, asleep between bytes and woken by UART0_IRQ, which only core
// 1's NVIC enables (docs/cores.md §2); core 0's blinks GPIO25 every 200 us.
use hal.{gpio, timer, uart}

core 1 {
    async fn main() -> never {
        var tx = uart.tx(GPIO0, baud = 115200)
        var rx = uart.rx(GPIO1, baud = 115200)
        loop {
            let b = await rx.read()
            await tx.write(b)
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        led.toggle()
        await timer.after(200.us())
    }
}
