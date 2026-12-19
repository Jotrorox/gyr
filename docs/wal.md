# CRC-32C and write-ahead logging

## Checksums

`std.math.crc32c` computes CRC-32C (Castagnoli, reflected polynomial
`0x82F63B78`). The existing `std.math.crc32` computes the IEEE variant used
by PNG and ZIP. For example, `crc32c.of("123456789")` is `0xE3069283`.

```gyr
use std.math.crc32c

fn checksum(first: &[u8], second: &[u8]) -> u32 {
    let c = crc32c.update(0xFFFFFFFF, first)
    crc32c.update(c, second) ^ 0xFFFFFFFF
}
```

`update` carries the raw register between chunks. The software path uses a
1 KiB table in flash. On hosts, `#[dispatch]` selects SSE4.2 on x86-64 or
the Arm CRC extension on AArch64 when available. Each hardware instruction
processes eight bytes and the software path handles the remaining bytes.

## Single-writer log

Add `wal = { path = "path/to/lib/wal" }` under `[deps]` and `use wal`.
The package requires a host filesystem. All operations are synchronous.

1. `wal.open(path)` creates the file if missing and takes an exclusive,
   nonblocking file lock. A competing writer gets `Error.Busy`. Keep the
   file at the same path and require every writer to honor the lock.
2. Call `wal.next(&mut log, &mut buf)` until `Ok(None)`. Each
   `Ok(Some(n))` delivers one verified payload in `buf[0..n]`, including
   empty records. Apply it before reusing the buffer. `wal.position(&log)`
   gives the byte offset immediately after the verified prefix.
3. `wal.append(&mut log, data)` writes one record and calls `file.sync`.
   For group commit, call `wal.stage` for each record, then
   `wal.sync(&mut log)` once. Wait for successful sync before acknowledging
   writes or making the changes durable in the main data file.
4. `wal.close(log)` consumes the owner and releases the lock, including
   on error paths. Close does not sync staged records.

### Recovery

| Result | Action |
|---|---|
| `ShortBuffer(n)` | Retry with room for at least `n` bytes. The cursor is unchanged. |
| `TornTail` | An incomplete header or payload remains. To discard that suffix, call `wal.repair_tail(&mut log)`. It truncates at the last verified boundary and syncs. |
| `Corrupt` | Stop replay. A full header or payload failed validation. Automatic repair is refused. |
| `ReplayRequired` | Finish replay or repair an incomplete tail before appending. |
| `Io(code)` | Examine the OS error. After a failed write, sync or repair the log is poisoned. Close and reopen for recovery. |

A staged record or a record whose sync failed can still appear after
restart. Make replay idempotent or track durable record identifiers in the
application. Group commit shares a sync across independent records. For an
atomic group, encode it in a single payload or supply a transaction protocol.

File sync uses the host's durability semantics. Creation of the directory
entry has a separate durability requirement on some filesystems. When that
matters, provision the log durably before accepting writes. The package
does not sync parent directories, rotate files or manage checkpoints.

### Record format

Each record starts with a 16-byte header. All integers are little-endian.

| Offset | Size | Meaning |
|---|---|---|
| 0 | 4 | ASCII `GWL1` |
| 4 | 4 | Payload length in bytes, up to 2³² − 1 |
| 8 | 4 | CRC-32C of the payload |
| 12 | 4 | CRC-32C of the preceding 12 header bytes |
| 16 | variable | Payload bytes, no padding |

The reader verifies the header before using the length. Checksums detect
accidental corruption within a record. Applications that need to detect
missing or reordered complete records should include sequence numbers.
