# The simulator's network device — the specification of `src/sim_net.c`

Phase 3, task 62 (the harness half): "sim_rv32.c gains a NetDevice model
backed by /dev/net/tun … so a simulated C6 appears as a host on a TAP
interface on the CI machine and the test script talks to it with a
200-line C client in test/net/ (no curl, no nc). Done: the simulated stack
answers ping, gets an address from a dnsmasq-free DHCP server implemented
in the same test client, serves a TCP echo to 32 concurrent connections,
and survives a 60-second fuzz of malformed frames from the client without
a trap; mote size reports ≤ 30 KB of RAM for the stack at 16
connections."

This file is the spec of:

| what | where |
|---|---|
| the model `netdev`: registers, a receive FIFO, an interrupt line (§2) | `src/sim_net.c`, listed in `cms_periph_kinds[]` |
| its host backends: none, a host program on a descriptor (§3), a Linux TAP interface (§4); `mote sim --net` | `src/sim_net.c`, `cmd_sim_cm` in `src/driver.c` |
| `SIM_BLOCKS`, the blocks a manifest gives the simulator's machine and no silicon has (§5) | `read_blocks` in `src/manifest.c`, docs/manifest.md §31 |
| the RP2350's block and its HAL module `hal.netdev` (§6) | `std/hal/devices/rp2350/simnet.mt`, `std/hal/netdev/` |
| the host program, `test/net/netclient.c`, and the gate's program `test/net/host/` (§7) | `test/net/host/run.sh`, the CI job `net-tap` |
| the ESP32-C3's block, the part of the run (§8) | `std/hal/devices/esp32c3/simnet.mt`, `std/hal/netdev/irq/irq.esp.mt` |

docs/net.md is the spec of the stack above the device; docs/sim_cm.md of
the machine, the bus and the peripheral interface the model plugs into
(its §8), which RV32 and Arm cores share (docs/sim_rv32.md §2). The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

## 1. Why a model, and where it sits

No part in the tree has a wired MAC, and the ESP32-C3's Wi-Fi is a blob
(task 64). So that the stack is tested as a host on a network before it
touches a radio, the simulator has a network block of its own: a model
with no silicon behind it, which hands the frames a program sends to the
host and the host's frames to the program. The program's side is one HAL
module over the block's registers that implements `hal.traits.NetDevice`
(docs/net.md §4), so the stack and the program are what they will be on
the board; only the `net.run(…)` line names another device.

docs/phase3.md §2 points 4 and 6 decided that the model belongs to the
simulator's machine record and that the TAP run is a CI job. The model is
a peripheral of the machine both kinds of core share, not of an RV32 core:
the run is on the ESP32-C3's machine, the plan's part (§8: its RV32 core,
the interrupt matrix, the full executor), and the same program runs
behind the RP2350's Hazard3 cores (`--target rp2350-riscv`) and its
Cortex-M33s.

## 2. The model (`netdev`)

A block of 32-bit registers, word access only (any other access is a bus
error, docs/sim_cm.md §6). Parameters: `irq N`, the interrupt line
(required, below `CM_MAX_IRQS`), and `mac V`, the station address's last
four bytes (`02:00:` then V's bytes from the highest; default
`0x00000062`: `02:00:00:00:00:62`, a locally administered address).

| offset | register | |
|---|---|---|
| 0x00 | `ID` | reads `0x4E455430` ("NET0" from its highest byte); writes are ignored |
| 0x04 | `CTRL` | bit 0 `rxie`: the line is high while `rxie` is set and a frame waits; other bits read 0 |
| 0x08 | `STATUS` | read only: bit 0 `rxavail` (a frame waits), bits 8..15 the frames waiting |
| 0x0C | `RXLEN` | read only: the length of the oldest frame waiting, 0 with none |
| 0x10 | `RXDATA` | read only: the oldest frame's next four bytes, its byte k at bits 8k..8k+7; past its end 0 |
| 0x14 | `RXNEXT` | write only (any value): the oldest frame is done; the next is the oldest, read from its start |
| 0x18 | `TXLEN` | write only: starts a frame of this many bytes |
| 0x1C | `TXDATA` | write only: the frame's next four bytes, as `RXDATA` gives them; bytes past `TXLEN` are dropped |
| 0x20 | `TXSEND` | write only (any value): the frame goes, `TXLEN` bytes (those not written are 0); a length outside 14..1514 sends nothing and counts the frame `bad` |
| 0x24 | `DROPS` | read only: frames from the host the FIFO had no room for |
| 0x28 | `MACLO` | read only: the station address's bytes 0..3, byte 0 at bits 0..7 |
| 0x2C | `MACHI` | read only: its bytes 4 and 5 at bits 0..15 |

The receive FIFO holds 16 frames (`NET_RX_FRAMES`) of 14 to 1514 bytes
(`NET_FRAME_MAX`): a frame of the host's arrives whole or not at all (no
room: `DROPS`; a length outside 14..1514: `bad`). Reads are free of side
effects except `RXDATA`'s position, which `RXNEXT` and a new oldest frame
reset. A sent frame goes to the backend at once (§3, §4), in order, at the
time of the `TXSEND` store; nothing is padded (the stack pads to 60 bytes
itself, docs/net.md §2). Reset empties the FIFO and the frame being
built, and clears `CTRL`; the counters and the host stay.

`--trace` names the registers (`NET.TXSEND=00000001`) and prints the
frames as events: `net: frame of N bytes sent`, `net: frame of N bytes
from the host`. The report line, when the block moved a frame or has a
host:

    NET       tx 1186 frames (113019 bytes), rx 6407 frames (1304138 bytes), 10 dropped, 0 bad, host fd (60384 syncs, quit)

(`host tap` for a TAP interface; after the syncs, how the host's side
ended: `quit`, `closed` when the stream ended or a write to it failed,
`refused` after a record the simulator refuses.)

## 3. A host program on a descriptor (`--net fd:N`)

    mote sim PROG.mt|PROG.hex --target PART [SCRIPT.sim] --net fd:N

The host program is on descriptor N of `mote sim` (a stream socket, as
`socketpair(AF_UNIX, SOCK_STREAM)` makes; the program that starts `mote
sim` hands it over). The two exchange **records**: one byte of type, two
bytes of length (big-endian), then that many bytes.

| from | type | length | meaning |
|---|---|---|---|
| simulator | `F` | 14..1514 | the program sent this frame |
| simulator | `T` | 8 | a sync at this time: the machine's time in ns, big-endian (cycles × 10⁹ / the machine's clock, rounded down) |
| host | `F` | any | a frame for the program: it enters the FIFO at the sync's time (or is dropped, §2) |
| host | `G` | 0 | the sync is over: the simulation goes on |
| host | `Q` | 0 | the run ends here (the report's `stop until`); so does the end of the stream |

**The sync.** Every 1 ms of the machine's time (`NET_QUANTUM_US`), at
the first step of the run at or after each multiple of it — the first at
time 0 — the simulator sends `T` and reads records until `G` or `Q`. The
host acts only between a `T` and its `G`, so the run is the same every
time: the host's frames enter at known times, and the host's clock is the
machine's (the `T` records). While the core sleeps, the sync is an event
of its own (the model's `next`), so a sleeping program still reaches
every sync. The frames the program sends go out as `F` records when they
are sent; the host reads them as they come and acts on them at the next
sync.

A record of another type from the host, a length beyond 1514 for `F`, or
a `T` read back (the host must not send one) is a simulator error that
ends the run. With `--net` the run has no limit of its own (the default 1
s is lifted): it ends when the host ends it, at `--until`, or at a
simulator error. A frame the program sends while no sync is open is
written at once (the host reads ahead); a host that stops reading stalls
the simulator, which is the host's to avoid.

## 4. A Linux TAP interface (`--net tap:NAME`)

On Linux, `--net tap:NAME` opens `/dev/net/tun` and attaches the TAP
interface NAME with one `ioctl` (`TUNSETIFF`, `IFF_TAP | IFF_NO_PI`):
the interface must exist (made by `ip tuntap add dev NAME mode tap user
USER`, so that an unprivileged `mote sim` may attach it) or the caller
must be allowed to make it. A sent frame is one `write`; frames from the
interface are read with `read`, at each 1 ms sync, every frame waiting.
Then the simulated part is a station on the interface: anything on the
host that speaks Ethernet to it reaches it, and what it sends appears on
the interface.

**Pacing.** The host's side runs in real time, so the machine's time is
kept from running ahead of the wall clock: at each sync, while the
machine's time since the attach is ahead of the wall clock's, the model
waits on the descriptor (`poll`) for the difference, taking frames as
they come. A simulator slower than real time is not held back; its time
then lags the host's, which the stack's timers tolerate (they only come
late).

**Quitting.** A frame from the interface of EtherType 0x88B5 (IEEE 802's
local experimental type) whose payload starts with the 13 bytes `mote-sim
quit` ends the run as `Q` does; it never reaches the FIFO. The client
sends it at its end so that the simulator prints its report.

On another system `--net tap:NAME` is an error: `--net tap: needs Linux's
/dev/net/tun; on this system use --net fd:N`. The TAP code is compiled on
Linux alone (`__linux__`), so the suite does not depend on it.

Errors of `--net`, before the run: a spec that is neither `fd:N` nor
`tap:NAME`; a descriptor that is not open; `/dev/net/tun` that cannot be
opened, or the `ioctl` refused (with the system's reason); a machine with
no `netdev` block (`the rp2040 has no network device (SIM_BLOCKS, docs/
sim_net.md §5)`); and `--net` on the AVR simulator.

## 5. `SIM_BLOCKS`: blocks the simulator adds to a part

A manifest's `BLOCKS` are the silicon's. `SIM_BLOCKS: [Block; N]`, in
the same shape, are blocks no silicon has: models that stand for a
resource of the host, which `cm_machine_from_manifest` adds to the part's
machine after `BLOCKS`. They are read with BLOCKS' checks (in the I/O
space, no overlap with each other or with a block of BLOCKS) and printed
with them by `--manifest`; nothing but the simulator's machine uses them.
A program that touches one on a board takes the bus fault an unmapped
address gives. docs/manifest.md §31.

## 6. The RP2350's block and `hal.netdev`

`std/hal/devices/rp2350/simnet.mt` (both core sections load it): a
`netdev` block `NET` at 0x5FFF0000 (0x1000 bytes, an address the RP2350
leaves unmapped, outside the atomic aliases of `ATOMIC`), its interrupt
SPARE_IRQ_5 (51), which no block of the part raises and neither executor
level uses (EXECUTORS has SPARE_IRQ_0 and 1); its registers `NET_ID` …
`NET_MACHI`; and the hook `net_irq_on()`, the NVIC's set-enable bit,
which the Hazard3 cores see through IRQ_ENABLES (docs/manifest.md §24.4).

`hal.netdev` (`std/hal/netdev/netdev.mt`, on any part with such a block):

```
netdev.open() -> NetDev          // the device; counters rx, tx
netdev.mac() -> [u8; 6]          // the station address the model gives
netdev.dropped() -> u32          // DROPS
send(d, frame)                   // TXLEN, TXDATA word by word, TXSEND; never waits
recv(d, buf)                     // the oldest frame into buf, then RXNEXT; with none:
                                 //   rxie, the waker, net_irq_on(), and wait
```

`recv` copies a frame in one poll, so a cancelled `recv` has taken a
whole frame or none (docs/net.md §4). The interrupt (`hal.netdev.irq`,
`irq.arm.mt`: `#[isr(SPARE_IRQ_5)]`) clears `rxie`, so a waiting frame
does not interrupt again, and fires the receiver's waker slot (the full
executor) or wakes the executor (the micro one), as `hal.uart.irq` does.

```
let dev = netdev.open()
net.init(netdev.mac())
net.dhcp()
let _ = spawn net.run(dev)
```

## 7. The host program and the gate (`test/net/`)

**`test/net/host/host.mt`** (mote.toml: the ESP32-C3, `[memory] net`
32 connections of 256 B each way): gets its
address by DHCP, logs it, and serves a TCP echo on port 7 with a
listener of limit 32, each connection served by a task of a
`#[pool(dynamic, stack = clients)]` (8 KB) copying through its own 128
bytes; every 10 s it logs the connections in use and the device's
drops.

**`test/net/netclient.c`** is the other station, one C11 file (POSIX;
its TAP side on Linux alone), built by the script with the compiler's
warnings. It speaks Ethernet frames itself — ARP, IPv4, ICMP, UDP, a
DHCP server and a TCP client, from the RFCs and sharing no code with the
stack — over either transport:

    netclient [-f SECONDS] [-p MS] [-c N] [-s SEED] fd -- COMMAND…   COMMAND with the socket on descriptor 3
    netclient [-f SECONDS] [-p MS] [-c N] [-s SEED] tap NAME         the TAP interface NAME (Linux)
    netclient [-c N] [-r ROUNDS] sock PORT CTLPORT                   a host's echo server (below)

In `fd` mode it makes the socket pair, starts COMMAND (`mote sim … --net
fd:3`) and speaks §3's records, its clock the `T` records'; in `tap` mode
it opens a packet socket on NAME (`AF_PACKET`, the interface brought up)
and its clock is the wall clock's, the frames it reads being the ones the
simulator wrote. In `fd` mode the frames it makes go out as records
before the sync's `G`, also those it makes in answer to a frame read
between syncs, so neither side ever writes while the other does not read.
The station is 10.62.0.1 (`02:00:00:00:00:01`); it answers ARP for that
address and for 10.62.0.77, the fuzz's sender, takes every frame on the
link whatever station it names (it is the only other one, and the fuzz
puts junk stations in the stack's ARP cache), and resets any TCP segment
for a port it has no connection on, from the address it was sent to, as
a host does. In order, each with a deadline of the clock that fails the
run:

1. **DHCP** (30 s, as a DISCOVER may be 4 s away when the client starts
   late, in tap mode): an OFFER for a DISCOVER, an ACK for a REQUEST, from
   10.62.0.1, to the client's station or to all as its broadcast flag
   asks: 10.62.0.2, mask /24, router and name server 10.62.0.1, a lease
   of 3600 s (RFC 2131 §4.3, RFC 2132's options 1, 3, 6, 51, 53, 54);
   then the program's log names the address;
2. **ping** (10 s): four echo requests (identifier 0x6262, sequence 1..4,
   56 bytes of payload), sent again every 500 ms until each is answered
   with its own bytes;
3. **TCP echo** (20 s): N connections (`-c`, 32) from ports 40000..,
   each a SYN with an MSS of 1460; once all N are established at the
   same time, 1000 bytes on each (a pattern per connection, in segments
   of at most the peer's MSS within its window), all echoed back right
   and in order; then a FIN on each and the server's FIN acknowledged
   (and acknowledged again if it comes again). Retransmission after 300
   ms of what is unacknowledged, go-back-N; at most 4 of the
   connections' frames per 1 ms;
4. **the fuzz**: for `-f` seconds (60) of the clock, one frame every
   `-p` ms (1) made from one of six good frames (an ARP request, an echo request, a
   UDP datagram to port 9, a SYN with options to port 7, a data segment
   of no connection, a DHCP OFFER of another transaction) by one of: cut
   short at a random length; one to four random bytes set to 0x00, 0xff
   or a random value; a header length or total length changed; a random
   frame of 14 to 1514 bytes (one in seven); then, for half of them, the
   IPv4 and the ICMP, UDP or TCP checksums made right again. The
   generator is a xorshift seeded by `-s` (1), so a `fd` run sends the
   same frames every time;
5. **after the fuzz** (20 s): a ping (sequence 5) and one TCP echo
   connection (port 41000) again;
6. the end: `Q` (fd) or the quit frame (tap), and in `fd` mode the
   simulator's exit status.

Every frame from the device must have a right IPv4 header checksum and
lengths, and a TCP segment a right checksum: one that does not fails the
run. It prints a line per step (`client TIME s  …`), the frames each way,
and `client ok`, or `client FAIL` and why, and exits 0 or 1 (2 for a
usage or system error). The plan's "200-line client" assumed the host's
own TCP would be used; this one carries its own small TCP so that the
same code runs over the socket pair on a Mac, where no TAP device exists,
and over TAP on Linux, with Linux's stack out of the path (the TAP
interface has no IPv4 address).

**The HTTP mode** (Phase 3 task 64, docs/wifi.md §9): `netclient -H PAGE
[-c N] [-r ROUNDS] [-w MS] fd -- COMMAND…` leases the address as above,
then opens N connections to port 80 (from ports 42000..), each fetching
`/temp` and `/` in turn on its one connection, ROUNDS of both, MS apart
(spread over the first MS), every response checked as
`test/hw/esp32c3/http_host.c` checks it (status 200, no `Connection:
close`, `/` the bytes of PAGE, `/temp` `{"seq": N, "c": X}` with X from
-40 to 125); then it sends nothing and times each connection from its
last response to the server's FIN, answers with its own FIN, and ends
when every connection is closed. Its lines are http.log's (`TIME info
conn K …`, the clock the `T` records'), which `test/hw/check_http.sh`
reads; a wrong response or a connection lost fails the run. The other
steps (ping, the echo, the fuzz) are not run. `test/hw/esp32c3/http.sh
--dry-run` runs it against `test/http/gate/net.mt`.

**The socket mode** (Phase 4 task 75, docs/os.md §3.5): `netclient [-c
N] [-r ROUNDS] sock PORT CTLPORT` is the same TCP echo through the
host's own sockets, against a host program's echo server on
127.0.0.1:PORT (test/uring/echo): N connections (`-c`, up to 20 000 in
this mode alone), non-blocking connects at most 64 in flight, each
closed with a reset (`SO_LINGER` 0, so no `TIME_WAIT` holds the next
run's ports); once all N are made, ROUNDS rounds (`-r`, 3) of a 32-byte
message naming the connection and the round on every connection, every
echo read back (`poll` over all of them) and compared; then one
connection to CTLPORT, a byte, and the line the server sends back (its
measurement of itself, idle) printed as `server: …`. A line per step
with its time, `client ok` or `client: error …` (exit 2) when a
connection, an echo or the measurement does not come within 120 s.
DHCP, ping and the fuzz are not run. The Linux container's copy is a
static linux-aarch64 build (test/uring/run.sh). `MS` is a `uint64_t`, so
the file builds with `-Werror` against musl and glibc as well as
Darwin's libc.

**`test/net/host/run.sh MOTE ROOT [fd|tap]`**: builds the client and
`host.mt` (with `--debug`, so the write hook's side table is loaded),
runs the client in the mode given (fd by default, in `./test/run.sh` as
`net:host`), and checks: the client's `ok`; the simulator's report with
no `fault` line, no write-hook hit and `stop until`; the program's log
with its address; and `mote size` of `host.mt` built with 16 connections
of 536 B: the `net` line at most 30 720 bytes. In fd mode the fuzz is one
frame every 10 ms of the 60 s (6000 frames, about 10 s of wall time;
one a ms is 59 999 frames and 80 s), and the steps without their times
(which move with the code the compiler makes), the logged address and
the size line are locked in `test/net/host/expected/` (`UPDATE=1`).

In tap mode it makes the interface `mote62` (`ip tuntap add … user`),
starts `mote sim … --net tap:mote62 --until 600s` in the background and
the client (`-f 60 -p 5`: 12 000 frames in 60 s of the wall clock, which
the simulator keeps up with) under `sudo -n` for its packet socket, and
deletes the interface after. It skips with its reason (exit 0) where
there is no Linux, no `/dev/net/tun`, no `ip`, or neither root nor `sudo
-n`; with `MOTE_TAP_REQUIRED=1` a skip is a failure. The CI job `net-tap`
runs it so on Linux; it cannot run on the Mac this was written on, so its
first run is CI's.

## 8. The ESP32-C3

The plan's part, and docs/phase3.md's choice for the run, on the C3's
interrupt matrix and full executor (task 56, docs/rv32.md §4.1):

- `std/hal/devices/esp32c3/simnet.mt`: a `netdev` block `NET` at
  0x60080000 (0x1000 bytes, cost 1: reserved on the C3, between the APB
  peripherals' last, 0x60043000, and SYSTEM's 0x600C0000), its `NET_*`
  registers, and `net_irq_on()`, which writes nothing: the startup routes
  every bound source to a CPU line of its own, so `CTRL.rxie` is the only
  enable;
- its source: the C3's matrix has 62, all named in VECTORS and none
  spare, and the matrix's model has a map register for each, so the block
  raises FROM_CPU_INTR3 (53), a software interrupt only a program raises
  through SYSTEM (the simulator's register file never does) and that no
  network program uses;
- `std/hal/netdev/irq/irq.esp.mt`, `#[isr(FROM_CPU_INTR3)]` (the ESP
  family's file wins over the Arm one, docs/manifest.md §19).

`test/net/host/` is a C3 project; run.sh runs it there with the 60 s fuzz,
measures the size line there, and runs it on the RP2350's Hazard3 cores
with a fuzz of 2 s.

