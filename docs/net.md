# std.net: Gyr's own TCP/IP stack

Phase 3, task 62 (the Gyr half): "Own TCP/IP over a NetDevice trait …
`std/net/` at Tier 2: Ethernet framing, ARP with a small cache, IPv4 (no
fragmentation, no options), ICMP echo, UDP, TCP with the state machine, a
receive window, retransmission with a single timer per connection,
delayed ACK and Nagle off by default, and a DHCP client; all buffers are
fixed-size and come from `[memory]` regions declared per connection
count, so `gyr size` prints the stack's RAM as one number plus a
per-connection number. The device side is one trait, `NetDevice` …, and
the stack is a task that owns the device and serves `TcpListener` /
`TcpStream` / `Udp` handles to other tasks over channels."

This file is the spec of `std/net/` (the package `net`: `src/`, and
`net.mem` in `mem/`), of `hal.traits.NetDevice`, of the mock devices
`std/test/net` and `std/test/loopback`, of `[memory] net` in gyr.toml
(`toml_net`, `ct_toml_net` in `src/comptime_io.c`; `modules_configure`
in `src/modreq.c`) and of the `net` line of `gyr size` (`print_net`,
`src/thumb_out.c`). The simulator's host-backed device (frames to and
from a host program on a socket or a Linux TAP interface), its HAL module
`hal.netdev`, the C test client and the plan's Done line over TAP are
docs/sim_net.md's, built on §4 and §10 (§13 below).

| module | files | what |
|---|---|---|
| `net` | `std/net/src/net.gyr` | addresses, `Error`, `Stats`, the core's `input`, `output`, `poll`, the task `run`, `service` |
| | `wire.gyr` | big-endian fields, the Internet checksum, the Ethernet and IPv4 headers of a frame being built |
| | `arp.gyr`, `ip.gyr` | ARP and its cache; IPv4 input, ICMP echo |
| | `udp.gyr`, `tcp.gyr`, `dhcp.gyr` | UDP sockets; TCP's state machine; the DHCP client |
| | `sock.gyr` | `TcpListener`, `TcpStream` |
| `net.mem` | `std/net/mem/mem.gyr` | `[memory] net`'s constants, and what there is one of per connection |
| `test.net`, `test.loopback` | `std/test/net/net.gyr`, `std/test/loopback/loopback.gyr` | `MockNet<n>`, `Loopback<n>` |

## 1. The layering

```
 tasks of the program        TcpStream.read/write, accept, Udp.send_to …      (sock.gyr, udp.gyr)
        │ copy bytes to and from a connection's rings; wait on its waiter sets; kick
 the stack's task            net.run(dev): recv │ timer │ kick, then input, poll, output   (net.gyr)
        │ plain calls, the time an argument
 the core                    input(frame, now, out) · output(now, out) · poll(now)
        │                    ARP · IPv4 · ICMP · UDP · TCP · DHCP over statics
 hal.traits.NetDevice        send(frame) · recv(buf)                          (§4)
```

**The core** is plain functions over statics. Nothing in it waits, and
it never reads a clock: the time is an argument, in ms, a `u32` that
wraps (every comparison is `before(a, b)`, the sign of `a -% b`).

- `input(frame, now, out) -> usize`: one received frame. What it
  changes is in the statics. A reply that needs nothing but the frame —
  an ARP reply, an echo reply, a reset for a segment no connection has a
  use for — is written to `out` and its length returned (0: none); it
  goes to the station the frame came from, with no ARP. Whatever the
  bytes are, `input` returns: a frame it cannot use is counted (`stats()`)
  and dropped (§10's malformed frames).
- `output(now, out) -> usize`: the next frame the stack has to send, or
  0. It is called until it gives 0. Order: ARP requests, the DHCP
  client's message, the UDP datagram, the connections one segment each
  starting after the one served last, then the ARP requests those
  attempts made.
- `poll(now) -> u32`: runs every timer due at `now` and gives the ms
  until the next (at most 30 000, `IDLE_MS`). What a timer makes the
  stack send comes from `output`.

Nothing is queued between the layers: whoever has a packet for an
address asks ARP each time `output` reaches it, and goes on holding its
packet — a connection its segment in its send ring, the UDP buffer its
datagram — until the answer is there or its own timer gives up. So no
frame is ever built that is not sent.

**The task** is `pub async fn run<D: NetDevice>(var dev: D)`, spawned
once with the device, which it owns from then on:

```
loop {
    poll(now); send every frame output(now) gives; wait = poll(now)
    select { dev.recv(&mut RXF) │ timeout_wait(wait ms) │ KICK.wait() }
    a frame: input(RXF, now, TXF), and its reply sent
}
```

Its clock is `exec.event`'s tick count turned into ms (the ticks since
the last look, whole ms added, the rest kept), so the task looks at
least every `IDLE_MS`: the 1 µs count of a Cortex-M part wraps after 71
minutes. The second `poll` is the wait: it sees the timers the sending
just started (a retransmission timer is armed when its segment goes).

**Tier.** `std/net/gyr.toml` says `tier = 2`, `requires =
["hal.NetDevice", "ram >= 64 KB"]`, checked against the part by the
manifest pass (docs/deps.md §7: the ATmega328P is refused there); and
`net` states `REQUIRES = "datastacks"` (docs/dma.md §7), the capability
the full executor runs on, so on the ATtiny85 the `use` is the one error
(`test/net/cfg_tier`). The stack uses the full executor's `Signal`,
`timeout_wait`, `exec.event`'s waker sets and clock, `hal.traits`, and no
other `hal` module: it is the same Gyr on every instruction set.

## 2. Addresses and frames

An IPv4 address is a `u32` in the order it is written: `net.ip(192, 168,
1, 2)` is `0xC0A8_0102`. A station address is a `[u8; 6]`. A frame is
what the device carries (§4): destination, source, EtherType, payload,
14 to 1514 bytes, no frame check sequence. The stack builds a frame
front to back in a `[u8; ..1514]`; the two it owns are `RXF` and `TXF`
(1516 bytes each). A frame shorter than 60 bytes is padded with zeros
(`eth_end`), so a device never has to.

Every IPv4 packet the stack sends has a header of five words, DF set, no
fragment offset, TTL 64, an identification that counts up from 1. The
checksum (`sum_add`, `sum_fold`: RFC 1071) is computed over the frame
being built and patched in.

```
net.init(mac)                       // the station address; first
net.set_addr(addr, mask, gateway)   // a fixed address (gateway 0: none), or
net.dhcp()                          // the DHCP client (§9)
net.seed(v)                         // entropy the program has, for sequence numbers and ports
net.addr() net.mask() net.gateway() net.dns() net.mac() net.lease()
await net.up() -> u32               // waits for an address
net.stats() -> Stats                // frames in and out, drops by layer, resets sent
net.now()                           // the stack's ms, as of the task's last turn
```

## 3. Memory: `[memory] net`, and the `gyr size` line

All of the stack's memory is static. What there is one of per TCP
connection is in `net.mem`, sized by gyr.toml:

```toml
[memory]
net = { connections = 16, rx = "536 B", tx = "536 B", sockets = 2, udp = "512 B" }
```

| key | `net.mem` | meaning | range | without it |
|---|---|---|---|---|
| `connections` | `CONNECTIONS` | TCP connections that exist at a time, in every state | 1 to 128 (`NET_MAX_CONNECTIONS`) | 4 |
| `rx` | `RX` | a connection's receive ring: its largest window, and the MSS it asks for (at most 1460) | 64 B to 16384 B | 536 B |
| `tx` | `TX` | a connection's send ring: bytes not yet acknowledged, then bytes not yet sent | 64 B to 16384 B | 536 B |
| `sockets` | `SOCKETS` | UDP sockets | 1 to 8 (`NET_MAX_SOCKETS`) | 2 |
| `udp` | `UDP` | each socket's receive queue, and the largest datagram sent | 64 B to 1472 B | 512 B |

`net.mem` holds `TCBS: [Tcb; CONNECTIONS]`, `RXB: [u8; CONNECTIONS *
RX]`, `TXB: [u8; CONNECTIONS * TX]` and nothing else: every static of
the module is an array of the connections. `Tcb` is RFC 9293 §3.3.1's
transmission control block, 88 bytes on a 32-bit part.

**How the numbers get there.** `net.mem`'s constants are array lengths,
which the type checker folds from the tree. So before names are
resolved, `modules_configure` (src/modreq.c), when `net.mem` is loaded,
reads `[memory] net` (`ct_toml_net`: the values that are in range) and
makes each constant's initialiser span that number in a source text of
its own, `gyr.toml ([memory] net)`: every pass then reads one number.
The full read of gyr.toml (`toml_net`, with the rest of `[memory]`)
reports what is wrong, at gyr.toml:

| error | |
|---|---|
| `[memory] net must be a table, as in net = { connections = 16, rx = "536 B", tx = "536 B" }` | `test/net/cfg_shape` |
| `[memory] net: connections must be a number from 1 to 128, not 0` (and `sockets … 1 to 8`) | `cfg_zero`, `cfg_keys` |
| `[memory] net: rx must be a size from 64 B to 16384 B, as in rx = "536 B", not "16 B"` (`tx`; `udp … 64 B to 1472 B`) | `cfg_small`, `cfg_keys` |
| `unknown key 'window' in [memory] net; expected connections, rx, tx, sockets or udp` | `cfg_keys` |

**`gyr size`** prints, after its bar, for a Cortex-M image that holds
the stack:

```
net      ram 23457 bytes: 4897 + 16 connections x 1160; task net.run<Loopback<4096>> 4168 bytes, its device's included
```

The per-connection number is the bytes of `net.mem`'s statics divided
by the connections; the other is the bytes of the module `net`'s statics
in RAM (the two frames, the ARP cache, the listeners, the UDP sockets'
queues and send buffer, the DHCP client, the counters); their sum comes
first. Sizes are the statics' own (the bar's `ram` adds the alignment
between them). The stack's task is named beside them and not added: its
state is the device, which the task owns, and a few words. Only what the
program reaches is there (a program that never receives has no `RXB`).

At 16 connections of 536 B each way the echo server's stack takes 23 457
bytes, against the plan's 30 KB (`test/net/run.sh`, §11); a connection
costs `88 + rx + tx`.

## 4. The device: `hal.traits.NetDevice`

```
pub trait NetDevice {
    async fn send(&mut self, frame: &[u8])
    async fn recv(&mut self, buf: &mut [u8; ..1514]) -> usize
}
```

The one thing the stack needs of a part. A frame is destination, source,
EtherType and payload, 14 to 1514 bytes, without the frame check
sequence, which the device adds and checks where its medium has one.

- `send` returns when the device has taken the frame: copied it, or sent
  it. Frames go out in the order they were sent. It cannot fail: a frame
  the medium loses is lost, as on any network.
- `recv` waits for the next frame, writes it to `buf` (cleared first)
  and gives its length, `buf`'s length after the call. A frame the
  device had no room for is dropped silently.
- **`recv` must be safe to cancel.** The task waits on it in a `select`
  and cancels it whenever a timer or a kick comes first (docs/exec.md
  §14.8): a cancelled `recv` has either handed over a whole frame or
  left it with the device. A device that copies a frame out in one poll
  (when its interrupt or its ring says one is complete) is.
- The stack filters by destination itself (its station or all), so a
  device may hand up everything it hears.

What implements it: a MAC's driver; the Wi-Fi driver's raw transmit and
receive (task 64: the driver hands up Ethernet frames); a simulator's
model of a part's network peripheral, whose HAL module implements the
trait over the peripheral's registers, the model moving frames to and
from a host socket or a TAP interface — the stack and the program do
not change. In tests: `MockNet` and `Loopback` (§10).

## 5. ARP (RFC 826)

A cache of 8 entries (`ARP_ENTRIES`), each free, asked for, or valid.

- A request for this host's address is answered to the asker's station.
  Sender address and station of an ARP packet update an entry there is;
  a new entry is made only from a packet for this host. Nothing is
  learned from an IP packet, but one from a host whose valid entry names
  the station it came from confirms the entry (its time starts again).
- `resolve(dst)`: the station of every host for a broadcast address
  (255.255.255.255, the network's); the destination's own on the local
  network, the gateway's beyond the mask; `R_NONE` with no address or no
  gateway. An address not in the cache gets an entry and a request.
- A request is sent at most three times (`ARP_TRIES`), 1 s apart
  (`ARP_RETRY`); then the entry is freed. An entry is believed for 60 s
  (`ARP_TTL`) after it was learned or confirmed.
- A full cache gives up the valid entry confirmed longest ago, else the
  one asked for longest ago.

## 6. IPv4 (RFC 791) and ICMP echo (RFC 792)

A packet is acted on only if: the frame is for this station or for all;
the version is 4 and the header five words (a header with options is not
parsed: the packet is dropped); the total length is at least the header
and at most what the frame holds (bytes after it are the device's
padding); it is no fragment (MF clear, offset 0); the header checksum
holds; and the destination is this host's — or, for UDP, a broadcast
address, or anything sent to this station while the host has no address
(a DHCP server may answer to the address it offers). TTL is not looked
at (the stack is a host).

ICMP: an echo request whose checksum holds is answered with its own
bytes. No other ICMP message is acted on, and the stack sends no ICMP
errors (a datagram for a port without a socket is dropped).

## 7. UDP (RFC 768)

```
net.udp(port) -> Result<Udp, Error>           // 0: a free port above 49151
u.port()
u.try_send_to(addr, port, data: &[u8]) -> Result<(), Error>
await u.send_to(addr, port, data)             // waits for the stack to take it
u.try_recv_from(buf: &mut [u8]) -> Result<From, Error>     // From { addr, port, len }
await u.recv_from(buf)
u.unbind()
```

A socket is a port and a queue of `udp` bytes: each datagram costs its
data and 8 bytes; one that does not fit is dropped (`drop_udp`).
`recv_from` copies the oldest into the caller's buffer, cut to it. A
checksum of zero is none; any other must hold. Sending goes through one
buffer of `udp` bytes for all sockets (`Again`, or `send_to` waits,
while the datagram before is still to go): the stack sends it when ARP
has the station, and drops it when 3 s (`UDP_HOLD`) pass without, or
there is no route. Every datagram sent has a checksum.

## 8. TCP (RFC 9293)

### 8.1 The state table

A connection is a slot of `net.mem` from its SYN to the end; `LISTEN`
is a listener's (port, limit), not a connection's. `s.state()` gives the
state (`net.CLOSED` … `net.TIME_WAIT`). Every state the RFC has is
implemented:

| state | segment or call | then |
|---|---|---|
| (listener) | SYN, the listener below its limit and a slot free (or one in TIME-WAIT nobody holds: it is taken) | SYN-RECEIVED; SYN,ACK sent |
| | SYN otherwise | dropped (`drop_syn`): the peer's retransmission tries again |
| (no connection) | RST | dropped |
| | anything else | RST sent: at the segment's ACK number if it has one, else `RST,ACK` acknowledging the segment (§3.10.7.1) |
| SYN-SENT (`try_connect`) | SYN,ACK acknowledging the SYN | ESTABLISHED; ACK sent |
| | SYN | SYN-RECEIVED (simultaneous open); SYN,ACK sent |
| | RST,ACK acknowledging the SYN | CLOSED, `Refused` |
| | an ACK of anything else | RST sent (none for a RST); the state stays |
| | RST without ACK; no SYN | dropped |
| | `close()` | the slot is free, nothing is sent |
| SYN-RECEIVED | ACK of the SYN,ACK (data and FIN on it are taken) | ESTABLISHED; a listener's connection waits for `accept` |
| | the peer's SYN again | the SYN,ACK again |
| | an ACK of anything else | RST sent |
| | RST at `rcv_nxt` | the slot is free (`Refused` after a simultaneous open) |
| ESTABLISHED | FIN | CLOSE-WAIT; ACK at once; `read` gives the data, then `Ok(0)` |
| | `shutdown()`, `close()` | FIN after what was written: FIN-WAIT-1 when it is sent |
| FIN-WAIT-1 | ACK of the FIN | FIN-WAIT-2 |
| | FIN | CLOSING; ACK at once |
| | FIN and the ACK of the FIN | TIME-WAIT; ACK at once |
| FIN-WAIT-2 | FIN | TIME-WAIT; ACK at once. Data is still read |
| | 60 s (`FIN_WAIT_MS`) without one, the stream closed | the slot is free |
| CLOSE-WAIT | `shutdown()`, `close()` | FIN after what was written: LAST-ACK |
| CLOSING | ACK of the FIN | TIME-WAIT |
| LAST-ACK | ACK of the FIN | CLOSED: the slot is free when the stream is closed |
| TIME-WAIT | 10 s (`TIME_WAIT_MS`) | CLOSED |
| | the peer's FIN again | ACK again; the 10 s start again |
| any synchronised state | RST at exactly `rcv_nxt` | CLOSED, `Reset` (RFC 5961 §3) |
| | RST elsewhere in the window | ACK sent; the state stays |
| | RST outside it | dropped |
| | SYN | ACK sent; the state stays (RFC 5961 §4) |
| | a segment wholly before `rcv_nxt` (a duplicate, a keep-alive, a FIN again) | ACK at once |
| | a segment ahead of `rcv_nxt` | not kept; ACK at once; inside the window its acknowledgment and window still count |
| | an ACK of what was never sent | ACK sent, the segment dropped |
| | data for a stream that was closed | RST sent, the slot free (RFC 1122 §4.2.2.13) |
| any | the retransmission limit | CLOSED, `Timeout`; nothing is sent |
| any | `abort()` | RST sent, the slot free |

`close()` on a stream with received data nobody read aborts instead (RFC
1122 §4.2.2.13). TIME-WAIT is 2 MSL with an MSL of 5 s: a slot is one of
few, and a listener may take one that nobody holds.

### 8.2 Receiving

The window advertised is the room in the receive ring (`rx`; no window
scaling, so at most 16 384). Its right edge moves only by a step —
`min(rx / 2, the MSS asked for)` — at a time and never back (RFC 1122
§4.2.3.3); when reading opens it by a step, an ACK says so at once. A
full ring advertises 0; a byte sent into it (the peer's probe) is not
taken and is answered with an ACK.

Only data at `rcv_nxt` is taken: a segment that starts before it is
taken from `rcv_nxt` on; **segments ahead are not kept** (no reassembly
queue: the peer retransmits them). Data that does not fit is cut, and a
FIN behind it not taken.

**The delayed ACK**: an in-order data segment is acknowledged after 40
ms (`DELACK`), or at once when a second one arrives first (RFC 1122
§4.2.3.2: at least every second segment), with any segment that goes
out meanwhile, and at once for a FIN, a duplicate, a segment out of
order or out of the window.

### 8.3 Sending

The send ring holds what is not acknowledged, then what is not sent.
A segment carries `min(what is left, the peer's window less what is in
flight, the segment size)`; the segment size is the peer's MSS option
(536 without one, RFC 9293 §3.7.1), at most 1460 and at most `tx`. The
last segment of what was written has PSH; a FIN rides on the last data.
The SYN carries the MSS option `min(rx, 1460)`; other options of a
peer's SYN are skipped by their lengths.

**Nagle is off**: every write goes as soon as the window allows.
`s.set_nagle(true)` holds less than a full segment while anything is
unacknowledged (RFC 896).

**One timer per connection**, which is at any time one of:

- the **retransmission timer** (RFC 6298): started when a segment that
  takes sequence space goes and none is in flight, restarted by an ACK
  of new data, stopped when all is acknowledged. When it comes, the
  timeout doubles (at most 60 s, `RTO_MAX`), and everything from
  `snd_una` goes again (`snd_nxt = snd_una`: go-back-N). After 8
  retransmissions of data or a FIN (`RETRIES`), 5 of a SYN or SYN,ACK
  (`SYN_RETRIES`), the next timeout ends the connection with `Timeout`.
  The timeout is 1 s before a round trip is measured (`RTO_INIT`), then
  `SRTT + max(1, 4·RTTVAR)` with RFC 6298 §2's estimator in ms, at
  least 200 ms (`RTO_MIN`; the RFC's SHOULD is 1 s, too long for a LAN).
  One segment at a time is timed, never a retransmitted one (Karn); an
  ACK of new data without a sample puts the timeout back to the
  estimate. The timer also runs while the peer's station is being asked
  for, so a peer that is not there ends the connection;
- the **persist timer**: with data to send, a window of 0 and nothing in
  flight, one byte goes past the window after the timeout, and again
  after twice as long (to 60 s), for as long as the peer answers; when
  the window opens, sending goes on from the oldest byte the peer has
  not taken;
- the **TIME-WAIT** timer (10 s), or FIN-WAIT-2's for a closed stream
  (60 s).

Beside it, a connection has the delayed ACK's deadline.

Initial sequence numbers and ephemeral ports (49152 to 65535) come from
a xorshift generator seeded from the station address and `net.seed`.

### 8.4 Deliberately not implemented

No reassembly of out-of-order segments; no SACK, timestamps or window
scaling (the options are skipped); no congestion window (slow start,
congestion avoidance, fast retransmit): the send ring, at most 16 KB, is
the bound, and loss is repaired by the timer alone; no urgent data (URG
is ignored, the bytes are data); no keep-alive; no path MTU discovery
(segments are at most 1460 bytes, DF set); no IP fragments either way,
no IP options, no ICMP errors sent or acted on, no multicast, no IPv6;
sequence numbers are not RFC 6528's (no keyed hash); the DHCP client
does not probe its address, decline, release or INIT-REBOOT.

## 9. The handles

A handle is the index of its slot. Each waiting form registers the
calling task in the slot's **waiter set** (`rxw`, `txw`, a listener's
`aw`, the UDP buffer's `UTXW`: an `Atomic`-free `u32` of ready bits, as
`Mutex` and `Watch` keep one, docs/exec.md §14.3) before it tries, so
what the stack's task changes after the try wakes it; and whatever a
handle does that the task must act on ends in `kick()`, a `Signal` the
task waits on. These are the channels between the tasks: the bytes go
through the connection's rings, copied by the task that reads or writes,
and nothing is copied twice. (A `Channel<T, N>` carries values to one
receiver and has one waiting sender, docs/exec.md §14.7; bytes through
one would be a second copy of every buffer.) Tasks of one executor do
not preempt each other, so the rings need no lock; the handles are for
tasks of the executor the stack's task runs on.

**Reading into and writing from the caller's fixed buffer are the basic
operations** (what `std.http` sits on):

```
net.listen(port, limit) -> Result<TcpListener, Error>
l.try_accept() -> Option<TcpStream>;   await l.accept() -> TcpStream;   l.stop()
net.try_connect(addr, port) -> Result<TcpStream, Error>     // at once, in SYN-SENT
await net.connect(addr, port) -> Result<TcpStream, Error>   // established, or why not

await s.read(buf: &mut [u8]) -> Result<usize, Error>
    // waits until bytes are there; copies as many as fit; Ok(0): the peer closed and all was read
s.try_read(buf) -> Result<usize, Error>          // Err(Again): nothing yet
await s.write(data: &[u8]) -> Result<(), Error>
    // all of data, waiting for room as often as it takes (std.stream's write, docs/http.md §2)
await s.write_some(data) -> Result<usize, Error>
    // waits for room; copies what fits (at least one byte) and gives how much
s.try_write(data) -> Result<usize, Error>        // Err(Again): no room, or the handshake still runs
await s.write_all(data) -> Result<(), Error>     // write's older name
await s.flush() -> Result<(), Error>             // until everything written is acknowledged
s.readable(); s.writable(); s.established(); s.state()
s.peer_addr(); s.peer_port(); s.local_port(); s.set_nagle(on)
s.shutdown()      // this end's FIN after what was written; reading goes on
s.close()         // gives the stream back: what was written is sent, then FIN; the stack ends the connection
s.abort()         // gives it back and resets the connection
net.in_use()      // connections that exist, of [memory] net's
```

`Error`: `Again` (the `try_` forms), `Reset`, `Refused`, `Timeout`,
`Closed` (written after `shutdown`), `NoSlots`, `InUse`, `TooLong`,
`NoRoute`. A read or a write with a deadline is `await
with_timeout(5.s(), s.read(&mut buf))`.

**`TcpStream` is affine** (`close` is its closer, docs/async.md §7): a
connection is one of few, so it is given back on every path, by
`close()` or `abort()`, and a cancelled task's glue closes it.
`TcpListener` and `Udp` are plain values: they are opened for the
program's life, one module has one `close`, and a dropped one only keeps
its port; `stop()` and `unbind()` give it back.

**A listener's limit**: `listen(port, limit)` — at most `limit`
connections of this listener exist at a time, from the SYN until the
slot is free, accepted or not; a SYN beyond that gets no answer. Up to 4
listeners (`LISTENERS`). `accept` gives established connections, lowest
slot first.

### 9a. The DHCP client (RFC 2131)

`net.dhcp()` instead of `net.set_addr`; `await net.up()` gives the
address. Messages are 300 bytes of BOOTP from port 68 to 67 with the
options 53 (the type), 55 (the mask, a router, a name server: 1, 3, 6)
and, in a REQUEST that answers an offer, 50 and 54.

| state | event | then |
|---|---|---|
| INIT | | a new transaction; DISCOVER from 0.0.0.0 to all, the broadcast flag set; SELECTING |
| SELECTING | OFFER (its transaction, this station) | REQUEST to all with the offered address and the server; REQUESTING |
| REQUESTING | ACK with a lease | BOUND: address, mask (/24 without one), router, name server; T1 and T2 from the server, else ½ and ⅞ of the lease |
| | NAK | INIT |
| SELECTING, REQUESTING | no answer | the message again after 4, 8, 16 … 64 s (no random second); after 4 REQUESTs, INIT |
| BOUND | T1 | RENEWING: REQUEST from the address (`ciaddr`) to the server alone, once its station has answered ARP (to all after 3.5 s without) |
| RENEWING | T2 | REBINDING: the REQUEST to all |
| RENEWING, REBINDING | no answer | again after half the time left to T2 (to the lease's end), at least 60 s |
| | ACK | BOUND, the new lease |
| | NAK, or the lease's end | the address is given up; INIT |

A message that is not an answer to this client (another transaction or
station, not a BOOTREPLY, no magic cookie, an option longer than the
message, a type the state does not wait for) is counted and dropped.
While the client runs, port 68 is its own.

## 10. Tests

**The mock devices** (`std/test/`):

- `test.net.MockNet<n>`: scripted. `put(frame)` queues a frame for the
  stack to receive; what the stack sends is captured; `take(&mut out)`
  hands the test the oldest captured frame; `pending()`, `sent`,
  `received`. Both ways the frames lie back to back in `n` bytes, each
  behind its length. `send` and `recv` complete at once (a `recv` with
  nothing queued waits for ever), so under `gyr test`, where no
  executor runs, `net.service(&mut dev, now, frames).block()` is a plain
  call: it receives `frames` frames, each through `input` at `now`, then
  runs `poll` and sends what `output` gives. The test is the clock.
- `test.loopback.Loopback<n>`: hands back every frame it is sent, so one
  stack talks to itself (`net.connect(net.addr(), port)` reaches the
  stack's own listener: both ends of a connection are slots of the one
  table) through the stack's task on the executor. `lossy(k)` loses every
  `k`-th frame. The stack's statics are the module's, so a program has
  one stack: a pair of stacks is two programs, which the simulator's
  host-backed device will give.

**`std/net/tests/`** (`gyr test std/net`, the RP2350; also in `gyr
test std` and its `--target rp2040` and `rp2350` runs; `[memory] net`: 4
connections of 256 B, 2 sockets of 128 B), 80 tests. `frames.gyr` is the
tests' own frame builder and checksum, written from the RFCs' header
layouts and RFC 1071 and sharing no code with the stack; the checksum is
first checked against RFC 1071 §3's example, and literal frames with
their sums worked out in comments anchor it: the ARP request and reply,
the echo request and reply, a UDP datagram each way.

| file | what |
|---|---|
| `arp.gyr` | the reply byte for byte; a request for another host; request then datagram; three requests, then given up; the gateway beyond the mask; no gateway; expiry at 60 s; confirmation by traffic; the ninth host replaces the first |
| `ip.gyr` | RFC 1071's example; the echo reply byte for byte, a full frame, a padded frame; bad header checksum; fragments (MF, offset; DF is none); options; another host's address, broadcast, another station; version, total length both ways, an EtherType; ICMP checksum, type, an unknown protocol |
| `udp.gyr` | send and receive byte for byte; queue order and bounds, the cut to the caller's buffer; checksum bad and zero; no socket; broadcast both ways; ports, `InUse`, `NoSlots`, `TooLong`, `unbind` |
| `tcp.gyr` | the handshake as server (SYN,ACK fields, MSS option) and as client; the SYN,ACK and the SYN retransmitted at 1, 3, 7, 15, 31 s and given up; refused; simultaneous open; data both ways; the receive window closing, a probe into it, and reopening by a step; the peer's window, the persist timer at 200 and 400 ms; retransmission at +200, +600, +1400 ms and the timeout back to the minimum; given up after 8; the timeout from a measured round trip (900 ms); duplicate, overlapping and out-of-order segments; an ACK on a segment ahead; the delayed ACK at 40 ms, the second segment, the piggyback; Nagle off and on; the peer's MSS, and none; the rings wrapping |
| `tcp_close.gyr` | passive close (CLOSE-WAIT, LAST-ACK); active close (FIN-WAIT-1, FIN-WAIT-2, TIME-WAIT, the FIN again, 10 s); FIN with the ACK of the FIN; simultaneous close (CLOSING); the FIN retransmitted, with and without its data; FIN with data, FIN again; FIN in SYN-RECEIVED; RST in SYN-RECEIVED, ESTABLISHED, FIN-WAIT-1, FIN-WAIT-2, CLOSE-WAIT, CLOSING, LAST-ACK, TIME-WAIT; RST not exact, outside the window, a SYN on a connection; an ACK of what was never sent in ESTABLISHED and SYN-RECEIVED; segments for no connection; a listener at its limit; the table at its limit and a TIME-WAIT slot taken; unread data and late data reset; 60 s in FIN-WAIT-2; close in SYN-SENT; `stop()` |
| `dhcp.gyr` | DISCOVER, OFFER, REQUEST, ACK with every fixed field and the options byte for byte; an answer to the offered address; DISCOVER at 4, 12, 28 s; four REQUESTs then INIT; NAK; five answers that are not this client's; renewing at T1 through ARP, unicast, and the next T1 from the new lease; the renewal again and the fallback to all; rebinding at T2; the lease's end |

The times in these tests are the spec's, worked out from the constants
above; each test runs from power-on.

**`test/net/run.sh`** (in `./test/run.sh` as `net`; `UPDATE=1` rewrites
`test/net/expected/`):

- the size line of §3 and §11;
- `std/net/examples/echo.gyr` on the simulator, the stack's task on the
  full executor over `Loopback`: connect, twelve bytes echoed, close,
  TIME-WAIT, the slot free;
- `test/net/lossy/`: 4000 bytes through the echo server and back over a
  loopback that loses every seventh frame, right and in order, both ends
  closed;
- **the malformed frames**, `test/net/malformed/`: six good frames (an
  ARP request, an echo request, a UDP datagram, a SYN with five options,
  a data segment of an open connection, a DHCP offer) and of each every
  copy cut short at every length (as it is, and with the IPv4 total
  length saying so) and every byte set to 0x00, to 0xff, one more, its
  lowest and its highest bit flipped, as it is and with every checksum
  made right again — so every length field says too little and too
  much (of BOOTP's 192 bytes of server and file name, which nothing
  reads, every sixteenth): 5244 frames. Built with `--debug` and run with the write hook's
  side table (docs/thumb.md §9): no trap, no hit, and the stack still
  answers an echo and a SYN; the counts are locked;
- a program without `[memory] net` (four connections), and the
  ATmega328P refused by the package's tier.

Golden cases: `test/net/cfg_*` (§3's errors, §1's tier), and the programs
above as `gyr check` cases. Compiler fixes this stack needed, each with
what catches it: `ROOTS_MAX_EVENTS` 512 → 4096 (src/roots.c; the test
image has more truncations of statics: `test/roots/many_truncations.gyr`);
`add_imm` in the Thumb backend borrowing a register where an access had
taken both scratch registers and its offset is beyond the instruction's
(src/thumb_sel.c; the echo example's build in `test/net/run.sh`).

## 11. Sizes

`test/net/run.sh` measures and locks (`test/net/expected/echo.txt`), for
`std/net/examples/echo.gyr` on the RP2350 with `[memory] net = {
connections = 16, rx = "536 B", tx = "536 B" }`:

| | |
|---|---|
| the stack's RAM | 23 457 bytes: 4 897 + 16 × 1 160 (at most 30 720, the plan's line) |
| the image | 25 734 bytes of flash: the stack, the full executor, the echo server and its client, the loopback device, the log (33 058 before the inlining rules and the flash/RAM merge of docs/passes.md §3, §9) |
| the stack's own code (`gyr size --driver std/net`) | 19 302 bytes (25 394 before), against the package's budget of 28 KB |

## 12. For the tasks that build on this

- **The simulator's device and TAP** (the rest of task 62): done,
  docs/sim_net.md and §13; 32 concurrent
  connections are `connections = 32`, each served by a task of a
  `#[pool(dynamic)]` (docs/exec.md §14.9); the table takes up to 128
  (task 64's gate serves 64, docs/wifi.md §8).
- **`std.http`** (task 63): `read` into and `write` (all of it, std.stream's
  contract; until task 64 `write` copied only what fit the send ring, and
  a response longer than the ring was cut: `test/http/gate/` is the case)
  from the task's
  buffer; `Ok(0)` is the end of the request stream; `close()` after the
  response (unread request bytes make it a reset: read to the end, or
  `shutdown()` first).
- **Wi-Fi** (task 64): the driver's receive callback runs in the blob's
  context; hand frames to `recv` through a ring and a waker slot
  (`exec.event.register`/`fire`), as a UART's receive does.
- A second executor's tasks (docs/exec.md §15) must not use the handles:
  the rings are not locked.

## 13. On the simulator's network device (task 62's harness)

docs/sim_net.md is the spec; what it means for the stack. `hal.netdev`
implements §4 over the simulator's `netdev` block (a frame copied in one
poll: `recv` is cancel-safe), so `test/net/host/host.gyr` is the echo
example with `net.run(netdev.open())` and `net.dhcp()`: 32 connections
(`connections = 32`, rings of 256 B), each served by a task of a
`#[pool(dynamic, stack = clients)]` (32 static slots and the stack's own
tasks would pass the full executor's 32 wakers, docs/exec.md §14.9). On
the ESP32-C3 (and on the RP2350's Hazard3 cores with a short fuzz),
`test/net/netclient.c` over `gyr sim --net fd:3` (`test/net/host/run.sh`, in the suite as `net:host`):

| Done line | measured |
|---|---|
| ping answered | four echo requests answered with their own bytes |
| an address from the client's DHCP server | 10.62.0.2 in the second ms, the program's log naming it |
| a TCP echo to 32 concurrent connections | 32 established at once, 1000 bytes each echoed right and in order, all closed both ways |
| a 60-second fuzz without a trap | 60 s of the machine's time, 6000 frames (one every 10 ms, seed 1; 59 999 at one a ms take 80 s of wall time), no fault, the write hook silent, then a ping and a connection answered |
| ≤ 30 KB of RAM at 16 connections | 23 457 bytes (`gyr size` of `host.gyr` with 16 connections of 536 B, on the C3) |

What the fuzz shows of the stack, by design: a SYN whose source the fuzz
changed holds a slot until its SYN,ACK gives up (63 s, §8.3), since
nobody answers ARP for that address; the log's count of connections in
use, every 10 s, rises to 20 during the minute. The listener's limit
bounds it, and the connection after the fuzz finds a slot.


## 14. On a host: the Tier 3 implementation (task 74)

On a host the OS has a TCP/IP stack of its own, and std.net's handles are
an implementation over it: the package's host family files
(`src/NAME.host.gyr`, loaded for a host in place of `NAME.gyr`,
docs/host.md §14) — `net.host.gyr` (`ip`, `Error`, `Stats`, `init`,
`set_addr`, `addr`, `up`, …), `sock.host.gyr` (`TcpListener`,
`TcpStream`: `listen`, `try_accept`, `accept`, `stop`, `connect`,
`local_port`, `set_nagle`, `try_read`, `read`, `try_write`,
`write_some`, `write`, `write_all`, `flush`, `shutdown`, `close`,
`abort`), `udp.host.gyr` (`Udp`, `From`: `udp`, `port`, `unbind`,
`try_send_to`, `send_to`, `try_recv_from`, `recv_from`), `dhcp.host.gyr`
(`dhcp()` does nothing, `lease()` is for ever) and empty `arp`, `ip`,
`tcp` and `wire` files — over std.os's sockets (docs/os.md §5, §12): a
`TcpStream` owns a non-blocking descriptor, and every wait is in the
executor's wake source. The names and types are the stack's, so a
program written against them builds for a host unchanged: std.http's
keep-alive server over `net.TcpStream` (test/os/http/http.gyr has
test/http/gate/net.gyr's serve lines, which test/os/run.sh compares, and
serves a client task over the loopback interface on both AArch64 hosts),
and std.net's UDP (test/os/netudp.gyr). Errors are the OS's errno mapped
to `Error` (`ECONNREFUSED` → `Refused`, `ETIMEDOUT` → `Timeout`,
`EADDRINUSE` → `InUse`, `EMFILE` → `NoSlots`, `EAGAIN` → `Again`, the
rest `Reset`); `listen` takes every address of the machine, its `limit`
the backlog; `net.udp(0)` lets the OS pick a port. Left out, as only a
stack has them: `input`, `output`, `poll`, `service`, `run`, `state`,
`established`, `readable`, `writable`, `in_use`, `try_connect`; `abort`
closes as `close` does (a reset needs `SO_LINGER`).
