# Interface discovery

`reticulum.discovery` exchanges interface advertisements on the SINGLE
destination `rnstransport.discovery.interface`. An advertisement describes
an interface a peer can use. It travels inside a signed Reticulum announce.
The library returns records and connection decisions to your application.
It never starts an interface or executes configuration commands.

## Publish an interface

Create [an Info value](src/discovery/wire.gyr) with
`discovery.new(kind, transport_id, name)`. The transport ID is the
16-byte hash of the transport identity. A network identity can sign
announcements for several different transports. Set `transport` to true
only when the advertised node forwards traffic. Costs use Q8.8 units.

| Kind | Interface-specific fields |
| --- | --- |
| `Backbone`, `TcpServer` | `host` and `port` |
| `I2p` | `host` containing the base32 peer address |
| `RNode` | `frequency`, `bandwidth`, `spreading_factor`, `coding_rate` |
| `Weave` | `frequency`, `bandwidth`, `channel`, `modulation` |
| `Kiss` | `frequency`, `bandwidth`, `modulation`. Use this for TCP clients with KISS framing too. |

Optional fields include coordinates, height and a 16-byte operator LXMF
address. Any `ifac_network` or `ifac_key` supplied is part of the advertised
data. Leave both empty unless you intend to share them with every reader.

The following host function prepares public application data. Call it with
a 299-byte buffer. Start `candidate` at zero and retain it across calls.
`None` means that the next batch can resume on a later tick.

```gyr
use reticulum.discovery

fn prepare_gateway(transport_id: [u8; 16], candidate: &mut [u8; 32],
    out: &mut [u8]) -> Result<Option<usize>, discovery.Error> {
    var info = discovery.new(discovery.Kind.Backbone, transport_id, "Gateway")
    info.transport = true
    info.host = "relay.example"
    info.port = 4242
    discovery.prepare(&info, None, discovery.DEFAULT_COST, candidate, 4096, out)
}
```

With a successful size `n`, pass `&out[..n]` as the application data to
`reticulum.announce` using `discovery.aspect()` and the [destination stamp](README.md#publish-an-address)
for that aspect. The 32-byte interface stamp covers the packed information.
The separate 14-byte destination stamp covers the announcing identity and
destination. Cache the former until the information changes. Python RNS
defaults to a six-hour advertisement interval with a five-minute minimum.

To encrypt, pass `Some(&network_public_key)` in place of `None` and use
the network identity to sign the outer announce. `prepare` generates new
ephemeral encryption material on every successful call. A 500-byte
announce with the standard stamp extension and no ratchet fits up to
266 packed public bytes or 175 packed private bytes. A public ratchet
takes another 32 bytes. For explicit control of entropy or scheduling,
use `pack`, `advance` and either `encode` or `encrypt`. The latter two
take an already computed proof.

## Receive and track advertisements

1. Verify the raw datagram with `reticulum.discover` or `transport.verify`.
   Dispatch only paths for `discovery.aspect()` to this handler.
2. Construct `discovery.policy(&sources, &blocked)` from arrays of
   16-byte identity hashes. Empty sources allow any signer. A blocked
   signer or transport is always rejected. The default required stamp
   value is 16. The decoder also verifies older 20-round HKDF stamps.
3. Call `discovery.receive(&path, network_secret, &policy, now)` with
   `None` for public-only discovery or `Some(&secret)` for a network
   identity. Use **seconds** for discovery timestamps. The result owns
   the information and proof. `discovery.info(&record)` borrows that
   record, and `display_name` writes its RNS-compatible display name.
4. Insert with `discovery.learn(&mut records, &record)` into a caller-owned
   array of `Option<discovery.Record>`. Reports of the same transport
   and display name update the last-heard time and repeat count.
   `status` changes after one day to unknown, three days to stale and
   seven days to expired. Call `prune` to remove expired and denied records.

## Connection events

Auto-connect is disabled until you set `policy.max_connections`. Pass
`choose` the records, policy, current time, count of automatic connections,
hashes of existing endpoints and a selection mode. Include manually
configured endpoints in the hashes using `endpoint_hash`. On
`Event.Connect(index)`, apply your own network policy to the selected
host, resolved addresses, port and identity before opening a connection.
A signed announcement alone does not establish trust in an endpoint.

- `Startup` ranks known transports by availability, stamp value and recency.
- `Fresh` considers available records as soon as they arrive.
- `Periodic` reserves a quarter of slots for new arrivals. Selection is
  deterministic by rank. For Python's randomized periodic selection, draw
  one available transport in the caller and pass a one-record slice.
- Call `monitor` with a separate `Watch` for each connection every five
  seconds. Twelve seconds of continuous downtime produce `Event.Detach`.
  `bootstrap` reports when to start or stop bootstrap interfaces.

Only Backbone transports are eligible. Python RNS 1.6.2 defaults to
accepting automatic connections to RNS 1.6.1 and later. This implementation
advertises its own name and version, so a Python peer with that default can
list it but will skip it for auto-connect. The `allow_unverified` option
relaxes the implementation and version check. Source filtering, cost
limits and endpoint checks still apply.

[The native tests](tests/discovery.gyr) cover stamps, validation, tracking
and policy. [The Python interoperability test](../../test/reticulum/discovery.sh)
checks the interface-specific maps, public and encrypted advertisements
and the RNS discovery hash with Python RNS 1.6.2.
