# ESP32-C3 flash investigation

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
| I2C and SHT40 | 1,590 | 1,344 |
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

## Where to invest next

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
GYR="$g" bench/size.sh
GYR="$g" test/hw/esp32c3/beacon.sh --dry-run
GYR="$g" test/hw/esp32c3/http.sh --dry-run
```

For a control, remove the explicit `opt` setting in temporary copies of
the projects with their relative paths preserved. The intermediate
experiments used local compiler builds with individual changes enabled.
