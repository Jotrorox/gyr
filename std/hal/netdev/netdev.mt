// The simulator's network device as a hal.traits.NetDevice (docs/sim_net.md
// §6): on a part whose manifest gives the simulator's machine a netdev
// block (SIM_BLOCKS, with its registers NET_* and the hook net_irq_on),
// std.net runs over it as it will over a MAC or the Wi-Fi driver, and the
// frames go to the host mote sim --net names (a program on a descriptor,
// or a Linux TAP interface):
//
//     let dev = netdev.open()
//     net.init(netdev.mac())
//     net.dhcp()
//     let _ = spawn net.run(dev)
//
// A frame goes as words through TXDATA and leaves with TXSEND; a frame
// comes as words from RXDATA and RXNEXT lets it go. recv copies a whole
// frame in one poll, so a cancelled recv has taken a frame or none
// (docs/net.md §4).

use exec.event
use hal.traits.NetDevice
use hal.netdev.irq as netirq

// The device; its counters of frames.
pub struct NetDev {
    pub sent: u32,
    pub received: u32,
}

pub fn open() -> NetDev {
    NET_CTRL = 0
    NetDev { sent: 0, received: 0 }
}

// The station address the model gives (MACLO, MACHI).
pub fn mac() -> [u8; 6] {
    let lo = NET_MACLO
    let hi = NET_MACHI
    [lo as u8, (lo >> 8) as u8, (lo >> 16) as u8, (lo >> 24) as u8, hi as u8, (hi >> 8) as u8]
}

// The frames from the host the device had no room for.
pub fn dropped() -> u32 { NET_DROPS }

// Hands the frame to the device (NetDevice's method: async, and it never
// suspends).
pub async fn send(d: &mut NetDev, frame: &[u8]) {
    let n = frame.len()
    NET_TXLEN = n as u32
    var i: usize = 0
    while i < n {
        var w: u32 = 0
        var k: usize = 0
        while k < 4 && i + k < n {
            w = w | (frame[i + k] as u32) << (8 * k as u32)
            k += 1
        }
        NET_TXDATA = w
        i += 4
    }
    NET_TXSEND = 1
    d.sent +%= 1
}

// The next frame into buf (cleared first); its length (NetDevice's method).
// With none waiting it sets rxie, whose interrupt wakes it.
pub async fn recv(d: &mut NetDev, buf: &mut [u8; ..1514]) -> usize {
    netirq.wanted()
    loop {
        if NET_STATUS.rxavail == 1 {
            buf.clear()
            let n = NET_RXLEN as usize
            var i: usize = 0
            while i < n {
                let w = NET_RXDATA
                var k: usize = 0
                while k < 4 && i + k < n {
                    buf.push((w >> (8 * k as u32)) as u8)
                    k += 1
                }
                i += 4
            }
            NET_RXNEXT = 1
            d.received +%= 1
            return buf.len()
        }
        event.register(&netirq.RX)   // its waker slot, before the interrupt
        NET_CTRL.rxie = 1
        net_irq_on()
        await event.pending()
    }
}
