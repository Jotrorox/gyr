# ESP32-C3 flash investigation

## December 2026 network feature selection

I rebuilt the release compiler at `8f2b750a` and measured the hardware
programs before editing. The HTTP starting point is 256 bytes smaller
than the preceding report. Only savings from the fresh baseline count
here. Both builds use the same radio archives, ROM symbols, heap sizes,
`opt = "size"`, page, sensor driver, logging and security configuration.

| Bytes, except function counts | BLE before | BLE after | HTTP before | HTTP after |
|---|---:|---:|---:|---:|
| Gyr flash | 11,638 | 11,125 | 58,362 | 55,210 |
| Whole flash | 332,724 | 332,211 | 443,844 | 440,692 |
| Static RAM including C and pools | 55,056 | 55,024 | 270,096 | 243,632 |
| Worst-case stack bound | 3,856 | 3,856 | 48,144 | 48,144 |
| Network statics | 0 | 0 | 79,137 | 77,271 |
| Standalone function rows including runtime and stubs | 78 | 78 | 202 | 194 |
| Of which net and net.mem | 0 | 0 | 49 | 44 |

HTTP saves **3,152 bytes of flash and 26,464 bytes of static RAM**.
BLE saves **513 bytes of flash and 32 bytes of static RAM**. The C deductions are unchanged at
378,126 + 7,356 for HTTP and 319,671 + 1,415 for BLE. Whole flash includes
the C initializers. The padded application file can stay the same size
when flash shrinks. The beacon file went from 396,400 to 396,144 bytes.

[Full function and module inventory](esp32c3.tsv) gives bytes by name,
with zero for an absent row. Function sizes include inlined callees.
Module sizes use original source locations and constants and sum to Gyr
flash with the runtime remainder. Do not add the two views together.
For example, `net.tcp_input` lost its separate 3,542-byte row when it
inlined. `net.run<Wifi>.poll` grew from 4,094 to 6,258 bytes, and the
whole TCP source shrank by only 392 bytes.

| HTTP source | Before | After |
|---|---:|---:|
| TCP | 6,188 | 5,796 |
| Socket operations | 1,922 | 1,684 |
| DHCP | 2,568 | 2,296 |
| UDP including DHCP framing | 1,222 | 294 |
| ARP | 1,708 | 1,660 |
| IPv4 and ICMP | 802 | 628 |
| Core | 1,702 | 1,574 |
| Wire | 1,170 | 1,144 |
| Connection memory | 886 | 842 |
| **Network subtotal** | **18,168** | **15,918** |
| HTTP | 7,766 | 7,098 |
| Wi-Fi, OS bindings and interrupts | 10,488 | 10,294 |
| WPA and AES | 10,052 | 10,052 |
| Main, including page | 3,014 | 2,988 |
| Executor and events | 1,974 | 1,904 |
| Formatting | 816 | 832 |
| HAL, device and sensor | 2,776 | 2,776 |
| Runtime, initial values and unattributed bytes | 3,308 | 3,348 |

### Experiments and constraints

* The old dispatcher tested packet bytes and mutable global state. An
  incoming protocol number is unknown at build time. Every branch
  appeared callable, including writes to queues and counters. Removing
  just an unused public API could not remove those writes. The new
  [reachability query](../docs/concept.md#how-gyr-keeps-binaries-small)
  observes independent API calls after ordinary constant propagation.
  A second fold drops the paths before async lowering. The HTTP image
  retains UDP length and checksum validation, DHCP and ARP for renewal.
  It drops enqueue, socket send, the UDP hold timer, active TCP open,
  unused counters and the DNS option value. The general resolver and
  IPv6 transport were already absent. This step measured 56,314 bytes.
* Two generated HTTP send machines differed in the mapped address space
  of the body and in the identity of one identical error literal.
  Giving each source literal a single flash backing allowed the existing
  representation checks to merge them. This measured 55,726 bytes.
  Distinct source sites remain distinct, and the existing rules for
  spawned tasks and separate address spaces still apply. The final HTTP
  build kept 40 instances and merged 12, previously 42 and 11.
* Combining the short and long response head writes, avoiding the nested
  write-some future and grouping equally aligned control fields took the
  image to 55,466 bytes. The write state went from 52 to 28 bytes. The
  response still fits head and body into one write when possible and
  stops on a failed head write.
* Removing 1,582 bytes of UDP sockets, queues and send state, 24 bytes of
  counters and four bytes of DNS state cut fixed network RAM to 3,287.
  Control blocks fell from 88 to 84 bytes. Both 536-byte rings stay on
  every connection. The driver task rose from 80 to 96 bytes. The
  separately reported net total excludes this task and alignment.
* Per-client state fell from 1,008 to 984 bytes after the write changes.
  The original formatted call kept formatter scratch and a by-value
  text argument across suspension. Formatting one sensor snapshot
  synchronously and lending the same capacity text to the response
  reduced the state to 832. Keeping just the keep-alive decision after
  routing brought it to 792. This last pair of changes saved no further
  aligned flash. At that point the pool used 64 × 792 = 50,688 bytes, down
  from 64,512.
* BLE never linked the IP stack. A 16-entry CRC-8 table measured 11,398
  bytes. Folding the two high feedback bits with shifts and XOR instead
  reached 11,381. Framing fell from 558 to 322 bytes and the remainder
  from 1,258 to 1,237. The other modules did not change. All 256
  feedback inputs are checked against bitwise polynomial division.
  The first table-free AVR build raised cursor simulation from 10,275
  to 10,805 cycles and seeded fuzz from 401,521 to 414,471.

### Follow-up measurements

* AVR now selects the original flash lookup at compile time. The two
  simulations are back to 10,275 and 401,521 cycles, with the original
  5,596 and 3,744 flash bytes. The table-free builds took 5,368 and
  3,494 bytes. Reusing the high shift brought cursor to 10,658 cycles,
  still slower than the lookup. The C3 keeps the table-free form.
* The radio queues derive their tail from head and count. Normal and
  front insertion preserve that invariant. A shared routine releases
  semaphore, queue and group waiters after the protected update.
  The two images each shed 32 bytes of queue RAM and one 256-byte
  flash alignment unit. Binding code fell by 146 bytes on BLE and 192
  on HTTP. Narrowing four more fields saved 64 bytes of RAM at the cost
  of 256 flash bytes on BLE, so the final layout keeps word accesses.
* The server's JSON body needs at most 29 bytes with the largest u16
  sequence and the longest signed q<8,8> reading. Reserving 32 in place
  of 128 reduced each handler to 696 bytes. The request buffer remains
  384 bytes, with the same 764-byte page, routes and ten-second timeout.
* The compiler previously treated a field-wise result on a loop back
  edge as if the previous result were still live. Tracking fresh
  temporaries removed the 48-byte timeout result, 12-byte match tuple
  and four-byte sample from persistent state. Nested reads shrank too.
  With alignment the final handler takes 624 bytes. The 64 slots use
  39,936 bytes, saving 10,752 more than the intermediate build.
  Poll-local temporaries still count toward stack bounds. The AVR stream
  fixture, for example, trades 14 bytes of static RAM for 14 on the stack.
* Dequeuing UDP no longer copies every remaining packet. In a full
  520-byte queue a zero-length first datagram used to move 512 bytes.
  The head cursor fits the RV32 socket's alignment gap. The HTTP reader
  now consumes complete pipelined requests in place and compacts partial
  ones before reading more. This cost 110 bytes in the HTTP module versus
  the preceding build and fit the same aligned image. The driver still
  copies frames out of the Wi-Fi ring. A cancelled receive leaves a whole
  frame available to the next poll.

### Device feature matrix

[bench/net.sh](net.sh) builds the same small programs for the C3 with
the simulator NIC, one TCP slot, 536-byte rings, one UDP socket and a
520-byte queue. Each uses the full executor and network task. The rows
give whole-image values, then the subset of RAM in network statics.
The baseline uses the new fixtures with the unmodified compiler and
standard library at `8f2b750a`. These controls do not replace either
hardware gate.

| Program | Flash before → after | Static RAM before → after | Stack before → after | Net RAM before → after |
|---|---:|---:|---:|---:|
| TCP connect and close | 19,394 → 13,502 | 5,660 → 3,388 | 496 → 400 | 5,549 → 3,287 |
| Static TCP echo | 20,930 → 15,550 | 5,772 → 4,576 | 544 → 496 | 5,549 → 4,391 |
| DHCP TCP echo | 20,930 → 18,622 | 5,772 → 4,628 | 544 → 512 | 5,549 → 4,443 |
| UDP echo | 20,420 → 10,346 | 5,840 → 4,504 | 656 → 512 | 5,549 → 4,273 |
| UDP send only | 19,148 → 8,306 | 5,676 → 3,876 | 464 → 288 | 5,549 → 3,753 |
| UDP receive only | 19,396 → 5,988 | 5,840 → 3,772 | 512 → 304 | 5,549 → 3,588 |
| UDP receive, clock and stats | 19,396 → 8,548 | 5,840 → 3,848 | 512 → 368 | 5,549 → 3,627 |
| DHCP only | 18,628 → 10,090 | 5,656 → 3,348 | 464 → 304 | 5,549 → 3,251 |
| DNS A | 23,500 → 13,170 | 6,684 → 5,356 | 1,216 → 1,088 | 5,549 → 4,277 |
| DHCP, DNS, UDP and TCP | 26,826 → 25,542 | 6,812 → 6,728 | 1,360 → 1,376 | 5,549 → 5,521 |

The stack column includes poll-local scratch. For UDP echo this added 48
bytes to the bound while static RAM fell by a further 60. The two TCP
echo servers isolate a 3,072-byte flash and 52-byte RAM cost
for DHCP including the address waiter. The combined program still needs
almost all its tables. The [locked matrix](net/sizes.txt) also checks
the actual handlers before inlining and final storage. See the
[user guide](../docs/networking.md#keeping-device-images-small) for sizing.

The order of the guards matters. A runtime test on the packet type
followed by a constant used to leave two definitions of the same
short-circuit result in the IR. The constant pass conservatively joins
them. Testing the feature first removed the remaining UDP input branch
from static TCP and an otherwise unreachable 520-byte receive queue
from send-only UDP. With no timers or clock reader, waiting directly
for a frame saved another 1,280 bytes of flash and 52 bytes of RAM in
the receive-only case. Its driver task fell from 56 to 20 bytes.
The RP2350 echo driver now uses 16,216 bytes, within a tightened
16 KiB package budget (previously 28 KiB).

### Sharing RV32 return sequences

With `opt = "size"`, the [RV32 backend](../src/rv32.c) emits one
register restore sequence per function. Earlier returns put their results
in the usual registers and jump forward to the last epilogue. A function
without saved registers keeps its local returns. The backend also keeps
local returns if the maximum instruction widths put a jump out of reach.

I compared the same workloads before and after the change, starting
from the compiler at `59a41832`. In `gyr build --asm test/hw/esp32c3/web/web.gyr`,
`serve.poll` had seven copies of a 58-byte epilogue and
`net.run<Wifi>.poll` had four copies of a 30-byte epilogue. Both now
have one. After branch relaxation the functions shrank from 7,232 to
6,896 bytes and from 6,258 to 6,174 bytes respectively. Together they
saved 420 bytes. The whole-image figures include other functions and
alignment.

| Bytes | Before | After | Saved |
|---|---:|---:|---:|
| HTTP Gyr flash | 55,210 | 53,930 | 1,280 |
| HTTP whole flash | 440,692 | 439,412 | 1,280 |
| HTTP simulator image | 31,879 | 31,111 | 768 |
| BLE Gyr flash | 11,125 | 10,869 | 256 |
| BLE whole flash | 332,211 | 331,955 | 256 |

Static RAM and stack bounds stayed at 243,632 and 48,144 bytes for HTTP,
55,024 and 3,856 for BLE. On the [network matrix](net/sizes.txt) above,
UDP echo and DNS A each shed 256 bytes of flash and the combined image
shed 512. The other seven flash sizes and all memory bounds held.

In the [three-return test](../test/rv32/size/returns.gyr), `pick` shrank
from 92 to 80 bytes. On `rv32full`, `main` took 106 cycles instead of
102 for three calls and stores. The simulator checked both words of each
result and the timing bounds. The DWARF dump shows the three source
locations and one set of restores. In a 600-second simulation all 120
beacon payloads matched the earlier run. The first arrived 114 microseconds
earlier and the rest one microsecond later. The simulated HTTP server
served 256 responses over 64 connections and closed all idle connections
after 9,999–10,000 ms.

### Choosing registers for shorter RV32 instructions

The next build kept the shared returns and the same two applications.
Many RV32 compressed instructions can only use `s0`, `s1` and `a0` through
`a5`. Previously a scratch register could use an argument register only
if it was free throughout the function. In explicit size mode the
[backend](../src/rv32.c) now checks whether the register is free from
the definition to the last use of a temporary. It also tries swapping
`s0` or `s1` with another saved register to shorten more instructions.

In the [register test](../test/rv32/size/registers.gyr), all six argument
registers are occupied on entry. Moving the array pointer from `s2` to
`s0` and reusing `a5` after the call turns four stores into `c.sw`.
The function shrinks from 68 to 60 bytes and keeps its 16-byte frame.

| Bytes | Shared returns | With register selection | Saved |
|---|---:|---:|---:|
| HTTP Gyr flash | 53,930 | 53,162 | 768 |
| HTTP whole flash | 439,412 | 438,644 | 768 |
| HTTP simulator image | 31,111 | 30,599 | 512 |
| BLE Gyr flash | 10,869 | 10,613 | 256 |
| BLE whole flash | 331,955 | 331,699 | 256 |
| BLE simulator image | 5,323 | 5,067 | 256 |

Whole-image savings include alignment before the interrupt entry.
The radio archives, static RAM and stack bounds stayed the same.
The [network benchmarks](net/sizes.txt) saved another 256 bytes each
for seven workloads and 512 for the combined image. UDP echo and DNS A
held steady. All 120 simulated beacon payloads matched the previous
ten-minute run. The HTTP simulation served 256 responses over 64
connections and closed all 64 after 9,999–10,000 ms idle.

### Goals and regression limits

| Gyr flash | Historical goal | Engineering goal | Enforced ceiling | Below goal |
|---|---:|---:|---:|---:|
| BLE | 6,144 | 10,752 | 10,613 | 139 |
| HTTP | 12,288 | 53,248 | 53,162 | 86 |

The [ceilings](gates.txt) also constrain static RAM and stack.
Both stack bounds include C-call allowances. The original targets remain
historical reference points. Even the 5,067-byte BLE stub plus 4,718
bytes of bindings exceeds 6,144 bytes, and the HTTP simulator image
alone exceeds 12,288 bytes.

TCP rings still take 68,608 bytes. Every further 16-byte reduction in a
handler saves 1,024 bytes. Eliminating the 1,516-byte receive frame
requires a way to lend a contiguous packet across the device interface
while preserving cancellation and handling wraparound. Shrinking windows
or serving fewer connections would change the workload.

### Verification on the development machine

The initial feature selection passed all 168 release and sanitizer
groups on Apple silicon, including 2,746 golden cases. Coverage was
90.92% overall with 71.80% minimum per file. The follow-up added two
golden cases for async lifetimes. Separate Linux debugger checks used
an AArch64 guest and x86-64 emulation.

At `f3f5a7fa` all 176 release groups passed in one run, including
2,786 golden cases. The full sanitizer run passed 173 groups. Three
groups exposed a mapped-memory return destination in shader reload.
The IR corpus, GPU and desktop groups passed on a new ASan/UBSan build
with the fix in `0fc86dba`, as did the new regression case. The network
test fed 5,244 damaged frames through the debug build without a trap
or an unexpected write. The coverage run passed 174 groups and the
Pico pseudo-terminal dry run passed separately with the same limits.
The combined counters measured 91.09% of 165,632 lines, with a minimum
of 72.06% per file.

Moving temporary values out of the async state also changed code
generation on the RP2040 and RP2350. Replacing just the async pass
with its predecessor reproduced all 33 previous unguarded firmware
hashes. The new pass changed three of those images. Guard costs stayed
the same for all 15 fixtures. In a fresh 601-second RP2350 simulation,
all 37,528 WS2812 frames arrived once and in order. Compared with the
old trace, 2,345 timestamps moved one microsecond earlier and the rest
were unchanged. The mean period was 16.013 ms.

The simulator NIC served 256 successful responses across 64 connections,
128 for each route. All 64 idle connections closed after 9,998–10,000 ms.
The host client also passed against its stand-in. The BLE simulator
emitted the same payloads as before for 120 regular frames and 19
sleep-cycle frames over two 600-second simulations.

### Physical ESP32-C3 verification

A USB-connected C3 revision 0.4 joined WPA2 and acquired an IPv4 address
by DHCP. On the final networking build, the 600-second client checked
37,898 responses on 64 persistent connections (18,941 pages and 18,957
JSON responses). All 64 idle closes arrived in 9,993–10,010 ms. Separate
three-request pipelines passed both in a single send and with the last
request split across sends.

An earlier run checked 37,912 responses but eight closes fell below the
9,500 ms lower bound, down to 9,469 ms from the last response. The
client measures from receipt, while the server starts waiting after
it queues the response. The test window is unchanged. Two subsequent
starts reported no access point and one reported reason 4. A reset
of the same flashed image led to the passing run.

No sensor was connected. The physical JSON responses carried the
initial zero sample. The sensor-dependent beacon emitted no frames.
A separate diagnostic initialized the BLE controller and confirmed nine
payload updates through HCI. This checks controller acceptance only.
Changing readings and framed beacon output were exercised in simulation.
Radio reception by a second device, physical stack high-water marks
and sleep current remain unverified.

## Historical investigation at b3f2f8d2

The same beacon and 64-connection web server from [the size table](sizes_gate.txt)
were built at `b3f2f8d2` and with explicit RV32 `opt = "size"`. The applications,
radio archives, protocol features and original goals are unchanged. The tighter
[regression limits](gates.txt) preserve the measured improvements.

| Gyr flash in bytes | Baseline | Size build | Saved | Goal | Still to save |
|---|---:|---:|---:|---:|---:|
| BLE beacon | 12,662 | 11,638 | 1,024 (8.1%) | 6,144 | 5,494 |
| HTTP server | 68,346 | 58,618 | 9,728 (14.2%) | 12,288 | 46,330 |

The beacon's OS and controller bindings alone use 5,008 bytes, leaving
1,136 bytes under the original goal for everything else. The server's
TCP/IP stack alone uses 18,168 bytes. Neither goal looks attainable by
adjusting the inliner alone.

## What the compiler changed

Each row adds one change to the preceding build. The deltas depend on
order, register allocation and alignment. In particular, the C3 interrupt
vector alignment can turn small differences into 256-byte steps.

| Cumulative experiment | Beacon | HTTP |
|---|---:|---:|
| Original compiler | 12,662 | 68,346 |
| Reduce repeated-call budgets to 3 | 12,406 | 66,554 |
| Simplify the resulting IR | 12,150 | 62,458 |
| Pack small zero-initialized globals near gp | 11,894 | 60,410 |
| Share copy and fill helpers more often | 11,638 | 58,618 |

* **Inlining.** The original IR cost budgets were 5 for ordinary calls,
  24 for calls in async bodies before state-machine lowering, and 300 for
  deciding when both a single-use callee and its caller are large. Across
  42 trial combinations, keeping 300 and setting both repeated-call
  budgets to zero produced 12,662 and 65,530 bytes. Setting all three to
  zero produced 14,206 and 71,682. The selected 3/3/300 setting improved
  both images while retaining small constant-folding opportunities.
  HTTP calls inlined before async lowering fell from 456 to 343.
* **Dead code and checks.** Reachability and the existing post-inline
  sweep already remove unused functions and statics. Running another
  dead-instruction pass alone left both totals unchanged. The useful step
  was to expose redundancies first. The size build reuses jump threading,
  value and memory forwarding, branch simplification and common expression
  elimination, then removes redundant checks and dead instructions.
  Final HTTP trap sites fell from 535 to 490, including 302 to 269 bounds
  sites. BLE stayed at 20. The initial range report (`--checks`) is
  earlier in the pipeline. Use `--traps` for the final count.
* **Specialization.** The beacon retained 11 instances, each with a
  single concrete choice for its generic function. HTTP retained 40 and
  merged 11, including RAM/flash variants of `net.write`, SHA-1 updates
  and HTTP append. Two HTTP send variants still appear before lowering.
  Inspect their generated state and address-space requirements before
  attempting more sharing. A large generic function used with just one
  device does not represent duplicate code.
* **Address generation.** The original HTTP gp window began at the low
  end of RAM. The 7,632-byte initialized data image already extended past
  its 4 KiB reach. Then a 64,512-byte task pool and packet buffers separated
  small globals. The size build places small objects first in unguarded
  Gyr BSS and prefers the BSS window when it covers more references and
  initialized data fills the first window. HTTP uncompressed `lui`
  instructions fell from 3,452 to 852 bytes across all changes.
* **Copies.** A 32-byte zero fill could emit 32 byte stores. The explicit
  size setting now shares helpers for copies over four bytes and fills
  over four elements. HTTP `sb` instructions fell from 4,992 to 2,912
  bytes across all changes. The register allocator and instruction
  selector use the same call decision.

## Where the flash goes

`gyr size` subtracts linked C flash **and** the initial values of linked C
data. For HTTP this is 444,100 − 378,126 − 7,356 = 58,618. For BLE it is
332,724 − 319,671 − 1,415 = 11,638. The application file also has headers
and page padding. The size gate excludes those.

The tables charge instructions to their original source spans after
inlining, plus flash constants. The baseline uses the same accounting
instrumented on the original compiler. Function and source tables are
two views of the same bytes. For example, the original beacon's
`exec.micro.run` occupied 5,130 bytes but just 62 bytes were attributed to
the entire `exec.micro` module. Much of the function was inlined driver
and application logic. Conversely, HTTP `serve.poll` grew from 3,420 to
7,728 bytes while the overall image shrank.

| BLE source | Baseline | Size build |
|---|---:|---:|
| OS bindings, objects and interrupts | 4,140 | 3,792 |
| BLE controller binding | 1,260 | 1,216 |
| BLE driver | 2,251 | 1,975 |
| I2C and sensor driver | 1,590 | 1,344 |
| Framing and CRC | 674 | 558 |
| Main and sample | 769 | 773 |
| Executor and events | 188 | 174 |
| Other device and HAL modules | 556 | 548 |
| Runtime, initial data, padding and unattributed bytes | 1,234 | 1,258 |

| HTTP source | Baseline | Size build |
|---|---:|---:|
| Network and network memory | 22,196 | 18,168 |
| WPA and AES | 11,974 | 10,052 |
| Wi-Fi, OS bindings and interrupts | 12,336 | 10,488 |
| HTTP | 8,556 | 7,946 |
| Executor and events | 3,114 | 1,974 |
| Main, including the 764-byte page | 2,808 | 3,000 |
| Formatting | 1,132 | 816 |
| Device, HAL and sensor | 2,744 | 2,776 |
| Runtime, initial data, padding and unattributed bytes | 3,486 | 3,398 |

### Controls and costs

Changing the listener limit, network rings' connection count and
the dynamic pool budget together in temporary copies gave these results.
The per-connection ring sizes stayed at 536 bytes each.

| Connections | Original flash | Size build flash | Network RAM |
|---:|---:|---:|---:|
| 64 | 68,346 | 58,618 | 79,137 |
| 16 | 68,090 | 58,618 | 23,457 |
| 1 | 68,090 | 58,362 | 6,057 |

The same machine code handles all connections. Even with the simulator
network device replacing the Wi-Fi path, [the HTTP fixture](../test/http/gate/net.gyr)
uses 35,031 bytes of flash. The [beacon with a stub controller](../test/hw/esp32c3/beacon/sim.gyr)
uses 5,580. These are separate programs, useful for isolating costs.
Neither qualifies for the hardware gate.

The reported stack bound increased from 3,792 to 3,856 bytes on BLE and
48,032 to 48,144 on HTTP. Static RAM stayed at 55,056 bytes on BLE and
increased from 270,080 to 270,096 on HTTP. Extra helper calls may cost
cycles. The ten-minute beacon simulation retained all 120 frame payloads
with slightly changed timestamps. The HTTP simulation served 256 requests
and timed out all 64 idle connections. The linked images reach the same
unmodeled radio accesses as before. Radio operation, throughput and power
on physical boards remain unverified.

## Earlier recommendations

1. **Network feature selection.** The 18,168-byte network total includes
   TCP 6,188, DHCP 2,568, socket operations 1,922, ARP 1,708, core logic
   1,702, UDP 1,222, wire helpers 1,170, memory 886 and IP 802. The
   generic poll and receive paths retain UDP handling even in a TCP
   application. Split general UDP sockets from DHCP transport first.
   Test DHCP renewals, malformed frames and the 64-client workload.
   The 1,222-byte UDP file includes required DHCP handling, so only a
   fraction is recoverable there.
2. **Shared machine code.** HTTP still spends 5,594 bytes on compressed
   register moves. Investigate copy coalescing for slice pairs across
   calls and resume blocks. Inspect repeated poll and return sequences
   before outlining them. Measure spills, stack bounds and throughput
   alongside any flash savings.
3. **BLE bindings.** Start with the 2,362 bytes attributed to OS objects.
   Look for shared queue and semaphore paths across C entry points.
   Preserve the callbacks the linked archives require. A bitwise CRC
   could trade cycles for part of the 256-byte lookup table. Even removing
   all 5,008 binding bytes would leave the beacon 486 bytes over budget.
4. **Revisit the platform assumption before promising either target.**
   A smaller controller interface or independently available ROM services
   would change the economics. Moving code into a new C archive would
   change the accounting. Compare total flash too, and keep the current
   feature-complete benchmarks as controls.

## Reproduce

From the repository root, run the following with a release build.
The module reports go to stderr. The benchmark checks the module totals
and binding subtotals against the two linked images.

```sh
root=$PWD
g=$root/build/gyr
(cd test/hw/esp32c3/beacon/src && "$g" size -v --std "$root/std" main.gyr)
(cd test/hw/esp32c3/web && "$g" size -v --std "$root/std" web.gyr)
(cd test/hw/esp32c3/web && "$g" size --tasks --std "$root/std" web.gyr)
GYR="$g" sh bench/net.sh
GYR="$g" bench/size.sh
GYR="$g" sh test/hw/esp32c3/beacon.sh --dry-run
GYR="$g" sh test/hw/esp32c3/beacon.sh --dry-run --sleep
GYR="$g" sh test/hw/esp32c3/http.sh --dry-run
```

For the network baseline, use the compiler and library at `8f2b750a`
with that revision's hardware programs. Copy the new `bench/net` sources
and manifest into the old tree and run `gyr size` on each source there.
The symbol checks intentionally fail on that revision. To reproduce the
older optimization-level comparison, remove the explicit `opt` setting
in temporary project copies with their relative paths preserved.
