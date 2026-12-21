# Scheduled Reticulum resources

Use the host API for reliable transfers over an established link. The
scheduler handles request windows, missing parts, map updates, deadlines,
proofs and cancellation. The application supplies the interface, a
monotonic clock in milliseconds and storage for the current segment.

See the [live paged RPC](../../test/reticulum/live/src/main.gyr) for
both directions with Python RNS. The [simulated transfers](tests/scheduling.gyr)
show packet loss, reordering, timeouts, compression and segmentation.

## Drive the event loop

Bind the session to its original interface. Decode packets there with
`packet.decode_mtu(raw, session.mtu)`. Keep one active upload per link.
Additional uploads can stay in `Queued` until the active one ends.
Maintain separate storage for receiving and sending.

1. Call the relevant `next_*` function after setup, after processing
   input and when the transfer's `due` time arrives.
2. Queue each nonempty output prefix on the link's interface, in order.
   Call again as soon as the interface has room. A zero length means
   wait for input or the next deadline.
3. Process any output before checking `resource.ended(state)`. A final
   call can return a proof or a cancellation packet. Stop scheduling
   timers for terminal states. Continue driving `link.poll` independently.

On `Error.ShortBuffer`, supply the required capacity and retry. A false
result from an input function means no progress. Duplicates, packets
for another transfer and late responses can all produce false. Check
the link's ingress interface before dispatching packets.

## Send an object

For an object of at most 4,096 bytes and MTU 500, nine part entries and
4,160 ciphertext bytes cover the uncompressed case. The sender encrypts
each segment once and uses bzip2 only when it reduces the body.

```gyr
use reticulum
use reticulum.link
use reticulum.resource

fn begin(l: &mut link.Link, data: &[u8], now_ms: u64,
    encrypted: &mut [u8; 4160], parts: &mut [resource.Part; 9],
    out: &mut [u8; 500]) -> Result<(reticulum.Upload, usize), reticulum.Error> {
    if data.len() > 4096 || l.mtu != 500 { return Err(reticulum.Error.Invalid) }
    var u = reticulum.start_upload(l, data, true, now_ms, encrypted, parts)?
    let n = reticulum.next_upload(&mut u, l, parts, encrypted, now_ms, out)?
    Ok((u, n))
}
```

Initialize the part table with `[resource.EMPTY; 9]`. Send `out[..n]`
and keep the returned upload, ciphertext and part table together. In
general reserve `token.sealed_len(segment_bytes + 4)` ciphertext bytes
and `resource.part_count(ciphertext_bytes, session.mtu - 36)` entries.
The segment limit is `resource.MAX_SEGMENT`, 1,048,575 bytes. Reserve one
negotiated MTU for output. Use separate input and output buffers.

- Pass RESOURCE_REQ, RESOURCE_RCL and PROOF/RESOURCE_PRF packets to
  `reticulum.upload_input(&mut u, l, &parts, &packet, now_ms)`.
- Drain `reticulum.next_upload(&mut u, l, &mut parts, &encrypted, now_ms, &mut out)`.
  This emits advertisements, requested parts, hash map updates and
  cache requests. A pending burst is immediately due.
- Read `u.sent` for the distinct parts transmitted and
  `reticulum.upload_offer(&u).count` for the segment's part count.
  `AwaitingProof` still accepts fresh requests for lost parts. Only a
  verified proof sets `Complete`.
- On each `Complete`, call
  `reticulum.advance_upload(&mut u, l, data, true, now_ms, &mut encrypted, &mut parts)`
  with the same full object. True queues the next segment. False ends
  the object. The sender reuses the storage after verifying the proof.

For RPC, metadata or external storage, prepare with `prepare_resource`,
set the advertisement flags and request ID as required, then call
`reticulum.upload(l, &prepared, segment)`. Use `resource.split` for
a file read one segment at a time. Include the length-prefixed metadata
in the first segment. Only the expected proof is retained from the
original segment, so its plaintext can be released at that point.

## Receive an object

Call `reticulum.read_offer(l, &packet, now_ms)` on RESOURCE_ADV. Check
the peer, advertised size, flags and application policy before allocating.
Ignore repeated advertisements for the same active hash. To decline,
send the prefix from `reticulum.cancel_resource(l, &ad, false, now_ms, &mut out)`.

For each accepted segment allocate `ad.count` part entries, `ad.size`
ciphertext bytes and `resource.segment_size(&ad)? + 4` scratch bytes.
The scratch limit bounds decompression even when the advertised transfer
is highly compressed. Start the first segment with
`reticulum.download(l, &ad, &mut parts)`. For later segments use
`reticulum.next_segment(&previous, l, &ad, &mut parts)` to check the
original hash, sequence, flags and request ID and reuse the learned rate.

- Pass RESOURCE, RESOURCE_HMU, RESOURCE_ICL and CACHE_REQUEST to
  `reticulum.download_input(&mut d, l, &mut parts, &mut ciphertext, &packet, now_ms)`.
- Drain `reticulum.next_download(&mut d, l, &parts, &ciphertext, &mut scratch, now_ms, &mut out)`.
  Send `out[..step.length]`. The scheduler requests missing parts
  and waits for required map pages before advancing.
- `reticulum.download_received(&d)` counts distinct received parts.
  Keep all storage private until `step.data` is `Some(bytes)`. That
  result borrows scratch and is returned once after authentication,
  optional decompression and hash verification. Consume it before
  reusing scratch. For metadata, call `resource.metadata(bytes)` on
  the first segment. Append subsequent verified segments in order.
- A completed download retains its 64-byte proof. Keep the handle for
  the chosen cache lifetime. On a matching CACHE_REQUEST, call
  `next_download` even though the state is `Complete`. It can replay
  the proof with empty storage slices and never delivers the data again.

## Timing and termination

The initial window is four parts with a floor of two and an initial
ceiling of ten. Four fast rate samples above 50 kbit/s raise the ceiling
to 75. Two very slow rounds below 2 kbit/s without any fast samples
limit the window to four. Successful windows grow by one. A timeout
reduces the window toward its current floor. Inspect `d.window` for
the active size, estimated bit rate, outstanding parts and retry count.

| Waiting for | Scheduler behavior |
| --- | --- |
| First request | Retry the advertisement four times at six link RTTs plus one second. |
| Parts or map page | Estimate the remaining airtime, allow 250 ms of grace and an additional 500 ms per retry. Retry up to 16 times without progress. |
| Subsequent request | Allow 96 measured RTTs plus 78 seconds for receiver retries and grace. |
| Final proof | Ask for the cached proof three times at three measured RTTs plus ten seconds. |

To stop locally, send the prefix returned by `abort_upload` or
`abort_download`. The state becomes `Cancelled`. The sender reports
a recipient's refusal as `Rejected`. Exhausted timers produce
`TimedOut` and a cancellation packet. A closed link produces `Failed`.
If final integrity verification fails, the receiver returns a rejection,
sets `Corrupt` and discards the link keys. Discard all scratch contents
on failure. A resource proof confirms the segment's bytes. Applications
that need confirmation of storage or processing should send a separate
application acknowledgement.
