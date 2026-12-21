# Host integration

Use [the dependency settings](README.md) with the TLS feature. Each
application owns its adapters and clock. The same protocol code works
with a cooperative event loop or Gyr tasks.

## Connect to a Python shared instance

The [working client](../../test/reticulum/shared/src/main.gyr) connects
to a [temporary Python instance](../../test/reticulum/shared.py). To use
an existing instance, select TCP in its Reticulum configuration.

```ini
[reticulum]
share_instance = Yes
shared_instance_type = tcp
shared_instance_port = 37428
```

Pass the configuration bytes to `interfaces.shared_port`. Pass the
result to `await interfaces.connect_shared(port)`. The adapter connects
to the loopback data port. Only use this with a trusted local instance.
The shared port carries HDLC frames. The Python control port uses a
different protocol. On platforms using abstract Unix sockets by default,
explicit TCP mode is required for this adapter.

Create one `interfaces.stream()` per TCP connection. Use
`await interfaces.send(&stream, &mut tcp, raw, &mut scratch)` and
`await interfaces.receive(&mut stream, &mut tcp, &mut out)`. The latter
returns the number of unframed bytes. Keep the stream across reads and
replace it on reconnect. Use at least `2 * max_frame + 3` scratch bytes.
Keep the input buffer stable through a partial read. Close the TCP
stream when the connection ends.

Python can own the serial, RNode, I2P, AutoInterface and other device
drivers, their configuration, background services and persistence.
The native Gyr endpoint can also run independently. Use the same stream
adapter with a normal TCP connection or `interfaces.stream(true)`
for KISS. For UDP, send raw packets with `net.send_addr` and receive
with `interfaces.datagram` using an MTU plus one byte of storage.
For a custom driver, feed datagrams to [the node](NODE.md) directly.
When configured, wrap IFAC before stream framing and unwrap it before
node ingress.

For [discovery](DISCOVERY.md), `interfaces.autoconnect` selects a
Backbone peer, resolves its name, checks each resolved IP and port
against the supplied socket addresses and connects directly to an
approved address. It returns the record index and TCP stream. Check the
peer's transport identity during tunnel synthesis. Apply any advertised
IFAC only if consistent with local policy. Use a timeout around network
operations. The application controls retries and connection lifetimes.

## Manage links and transfers

Use `sessions.new<8, 64>()` for eight concurrent links and 64 remembered
inbound handshakes. Use monotonic milliseconds for all session calls.
An event's nonzero `length` means send that prefix of the output buffer
on its `interface_id`. Discard output on error.

1. For an outgoing link, pass a verified path, MTU, interface bitrate
   and stamp work budget to `sessions.connect`. Repeat on `None` within
   your chosen deadline. For incoming LINKREQUEST packets, check the
   destination and admission policy before calling `sessions.accept`.
2. Decode subsequent LINK packets with `packet.decode_mtu` and pass
   them to `sessions.receive` with the actual ingress ID. It handles link
   proofs, RTT, keepalives, identification and close. A `Payload` event
   still needs the appropriate authenticated packet or resource handler.
3. Access the connection as `pool.slots[event.index].connection`.
   Use the [channel API](README.md#integrate-other-layers) or the
   [transfer scheduler](TRANSFERS.md). Bind application state to the
   link ID. Slots are reused after close or timeout.
4. Call `sessions.tick` until it returns `None` on timer ticks. Use
   `sessions.close` for a local shutdown. Clear any pending application
   state on close, timeout or interface removal.

The [concurrent sessions test](tests/sessions.gyr) drives both ends
of two links and interleaves their transfers. The native node's queue
uses MTU 500. Send larger direct-link packets on their adapter without
passing through that queue.

## Save identities and restart

Use a private directory. `storage.save_identity` and `load_identity`
use Python's raw 64-byte identity file. Never silently replace a key
after a failed load. `ratchet.new()` starts a fresh set of up to 512
private keys with a 30-minute rotation interval. Use `ratchet.load`
with the identity public key to verify an existing signed file. The
signature authenticates the keys. It provides no encryption at rest.

Call `storage.publish` at startup and for the destination's `Refresh`
events. It rotates keys when due, saves before publishing, signs the
announcement and schedules the next refresh. Choose a nonzero refresh
interval appropriate for the adapter. Use `ratchet.private_keys` with
`reticulum.receive_ratchets`. The node caches a verified peer's public
ratchet for up to 30 days, subject to capacity, including when a later
announcement omits the key. It never rewrites the signed announce.

`storage.save_routes` signs route snapshots with the local identity.
Provide `77 + N * (node.RECORD_MAX + 2)` bytes of scratch space for a
node of capacity N. Restore with `storage.load_routes` after attaching
interfaces in the same slots and applying local blocks. Supply Unix
milliseconds for elapsed downtime and monotonic milliseconds for new
deadlines. A signature failure or backward wall clock rejects the file.
This Gyr format is separate from the Python daemon's database. Active
links, replay windows and transfers are transient.

## Management and blocklists

Use `management.query` and `management.request` to prepare an RPC for
`/status`, `/path` or `/list`. `management.address` derives the correct
destination. Send the resulting request over an authenticated link.
Match the returned response to the outstanding request ID.

On `rnstransport.remote.management`, pass the identified responder link,
an explicit allow-list of identity hashes and the parsed request to
`management.authorize`. Reject errors. Use `management.status` with
host-supplied MessagePack statistics or `management.table` with entries
from `path_row` or `rate_row`. Each row borrows its buffer. Wrap the
result with `link.response` and use a resource if the result exceeds
the negotiated MDU.

Publish `/list` only on the separate `rnstransport.info.blackhole`
destination. Check `management.list_request` and call
`management.write_list`. For subscriptions, create one
`management.subscribe` per trusted source. Poll with monotonic time.
On `Connect`, resolve the destination and open a link, then call
`management.fetch`. On `Request`, fetch on the existing link. Decode
and authenticate the packet or assembled resource before passing the
response to `management.apply_list`. The updater checks peer, link ID,
request ID and deadline. Keep the previous list on failure. Reasons
borrow the response buffer. Merge trusted lists with local policy and
pass the resulting slice to `node.set_blocks` to replace the active set.
See [management tests](tests/management.gyr).
