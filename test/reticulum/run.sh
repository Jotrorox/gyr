#!/bin/sh
# Optional interoperability checks. Every RNS instance uses temporary local storage.
set -eu
gyr=$1
root=$2
if ! python3 -c 'import RNS; assert RNS.__version__ == "1.6.2"' >/dev/null 2>&1; then
    if [ "${RNS_REQUIRED:-0}" = 1 ]; then
        echo "Reticulum interoperability requires Python rns 1.6.2" >&2
        exit 1
    fi
    echo "skip  Reticulum interoperability requires Python rns 1.6.2"
    exit 0
fi
. "$root/test/timeout.sh"
sh "$root/test/reticulum/discovery.sh" "$gyr" "$root"
sh "$root/test/reticulum/route.sh" "$gyr" "$root"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-reticulum.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --locked "$root/test/reticulum" -o "$tmp/peer"
"$gyr" build --locked "$root/test/reticulum/live" -o "$tmp/live"
"$gyr" build --locked "$root/test/reticulum/shared" -o "$tmp/shared"
cd "$tmp"
bounded 20 python3 "$root/test/reticulum/shared.py" || exit $?
bounded 35 python3 "$root/test/reticulum/live.py" || exit $?
test -f live-ok
python3 - <<'PY'
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
from RNS.vendor import umsgpack
import bz2, RNS, subprocess
from RNS.Cryptography.Token import Token
from RNS.Buffer import StreamDataMessage
from RNS.Channel import Envelope, Channel
from RNS.Resource import ResourceAdvertisement

def read(name):
    packet = RNS.Packet(None, Path(name).read_bytes())
    assert packet.unpack()
    return packet

identity = RNS.Identity.from_bytes(bytes(range(64)))
dst = RNS.Destination.hash(identity, "sample", "inbox")
Path("request").write_bytes(b"\0\0" + dst + b"\0" + identity.encrypt(b"from Python"))
# Use the known initiator keys to let the two programs exchange packets
# without keeping an IPC connection or running a transport daemon.
seed = bytes.fromhex("9d737e344c488dffc5cb27dc9b7cf1b66b31cca859fc2f1e2d460c2993bcc0d6")
keys = RNS.Identity.from_bytes(seed + bytes(range(96,128))).get_public_key()
address = RNS.Destination.hash(identity, "gyr", "tests")
signal = RNS.Link.signalling_bytes(500, RNS.Link.MODE_DEFAULT)
request = RNS.Packet(None, b"\x02\0" + address + b"\0" + keys + signal)
assert request.unpack()
server = RNS.Link(owner=SimpleNamespace(identity=identity),
                  peer_pub_bytes=keys[:32], peer_sig_pub_bytes=keys[32:])
server.set_link_id(request)
server.handshake()
with patch.object(RNS.Transport, "outbound", return_value=True) as send:
    server.prove()
    Path("link-proof").write_bytes(send.call_args.args[0].raw)
data = RNS.Packet(server, b"link from Python")
data.pack()
Path("link-data").write_bytes(data.raw)
envelope = Envelope(None, StreamDataMessage(42, b"ping", eof=True), sequence=0)
channel = RNS.Packet(server, envelope.pack(), context=RNS.Packet.CHANNEL)
channel.pack()
Path("channel").write_bytes(channel.raw)
server.rtt = 0.125
transfer = RNS.Resource(b"r"*800, server, advertise=False, auto_compress=False)
advert = RNS.Packet(server, ResourceAdvertisement(transfer).pack(), context=RNS.Packet.RESOURCE_ADV)
advert.pack()
Path("resource").write_bytes(advert.raw)
assert len(transfer.parts) == 2
for index, part in enumerate(transfer.parts):
    part.pack()
    Path(f"part{index}").write_bytes(part.raw)
assert identity.to_file("python-identity")
keys_file = Path("python-keys")
packed = umsgpack.packb([bytes([i])*32 for i in range(20)])
keys_file.write_bytes(umsgpack.packb({"signature": identity.sign(packed), "ratchets": packed}))
RNS.Transport.blackholed_identities = {identity.hash: {"until": 1234, "reason": "demo", "source": identity.hash}}
Path("blocklist").write_bytes(umsgpack.packb(RNS.Transport.blackhole_list_handler(*([None]*6))))
with open("python-window", "wb") as stream_file:
    for i in range(65538):
        msg = StreamDataMessage(12, bytes([i % 256]), eof=i == 65537)
        stream_file.write(Envelope(None, msg, sequence=i % 65536).pack())
subprocess.run(["./peer"], check=True, timeout=15)
rx = Channel(SimpleNamespace(rtt=0.05))
rx._register_message_type(StreamDataMessage, is_system_type=True)
received = bytearray()
def collect(message):
    assert message.stream_id == 13 and message.eof == (len(received) == 65537)
    received.extend(message.data)
    return True
rx.add_message_handler(collect)
frames = Path("gyr-window").read_bytes()
for i in range(0, len(frames), 9):
    rx._receive(frames[i:i+9])
assert received == bytes(range(256))*256 + b"\x00\x01"
print("ok    Reticulum channel sequence rollover, 65538 frames each way")
ratcheted = RNS.Destination(identity, RNS.Destination.OUT, RNS.Destination.SINGLE, "sample", "inbox")
ratcheted.enable_ratchets("gyr-keys")
assert len(ratcheted.ratchets) == 21 and ratcheted.ratchets[1:] == umsgpack.unpackb(packed)
assert identity.decrypt(read("direct-max").data) == b"D"*399
assert read("plain-max").data == b"P"*481
assert umsgpack.unpackb(Path("blocks").read_bytes()) == RNS.Transport.blackholed_identities
RNS.Transport.blackholed_identities.clear()
def rpc(name):
    ts, path, value = umsgpack.unpackb(Path(name).read_bytes())
    assert ts == 42 and path == RNS.Identity.truncated_hash(("/"+name).encode())
    return value
assert rpc("status") == [True, False]
assert rpc("path") == ["table", dst, 3]
assert rpc("list") is None
assert RNS.Identity.from_file("gyr-identity").get_private_key() == identity.get_private_key()
path_row = umsgpack.unpackb(Path("path-row").read_bytes())
rate_row = umsgpack.unpackb(Path("rate-row").read_bytes())
assert path_row["value"] >= 23.5 and path_row["lr_cost"] == 12.5
assert path_row["hash"] == dst and path_row["interface_hash"] == bytes([7])*32
assert rate_row["timestamps"] == [10, 20] and rate_row["rate_violations"] == 1
with patch.object(RNS.Transport, "owner", SimpleNamespace(
        get_path_table=lambda max_hops: [path_row], get_rate_table=lambda: [rate_row],
        get_interface_stats=lambda: {}, get_link_count=lambda: 7), create=True):
    assert RNS.Transport.remote_path_handler("/path", rpc("path"), None, None, identity, 42) == [path_row]
    assert RNS.Transport.remote_path_handler("/path", ["rates", dst], None, None, identity, 42) == [rate_row]
    assert RNS.Transport.remote_status_handler("/status", rpc("status"), None, None, identity, 42) == [{}, 7]
print("ok    Reticulum signed ratchet files, direct limits, management RPC and blackhole list")
assert read("link-request").raw == request.raw
rtt = read("rtt")
assert rtt.destination_hash == server.link_id and rtt.context == RNS.Packet.LRRTT
assert umsgpack.unpackb(server.decrypt(rtt.data)) == 0.125
reply = read("link-reply")
assert reply.destination_hash == server.link_id
assert server.decrypt(reply.data) == b"link from Gyr"
ack = read("channel-proof")
assert ack.destination_hash == server.link_id and ack.packet_type == RNS.Packet.PROOF
assert ack.data[:32] == channel.get_hash() and server.validate(ack.data[32:], channel.get_hash())
echo = read("channel-reply")
assert echo.destination_hash == server.link_id and echo.context == RNS.Packet.CHANNEL
response = Envelope(None, raw=server.decrypt(echo.data))
stream = response.unpack({StreamDataMessage.MSGTYPE: StreamDataMessage})
assert response.sequence == 0 and stream.eof and stream.stream_id == 42 and stream.data == b"pong"
receipt = read("resource-proof")
assert receipt.destination_hash == server.link_id and receipt.context == RNS.Packet.RESOURCE_PRF
assert receipt.data == transfer.hash + transfer.expected_proof
offered = read("offer")
assert offered.context == RNS.Packet.RESOURCE_ADV
ad = ResourceAdvertisement.unpack(server.decrypt(offered.data))
assert ad.n == 1 and ad.d == 800 and ad.f == 3
encrypted = Path("ciphertext").read_bytes()
assert len(encrypted) == ad.t and bz2.decompress(server.decrypt(encrypted)[4:]) == b"r"*800
assert ad.h == RNS.Identity.full_hash(b"r"*800 + ad.r)
assert ad.m == RNS.Identity.full_hash(encrypted + ad.r)[:4]
announce = read("announce")
assert announce.destination_hash == dst
assert RNS.Identity.validate_announce(announce)
assert RNS.Identity.recall_app_data(dst, _no_use=True) == b"echo"
sent = read("request")
proof = read("proof")
assert proof.packet_type == RNS.Packet.PROOF
assert proof.destination_hash == sent.getTruncatedHash()
assert proof.data[:32] == sent.get_hash()
assert identity.validate(proof.data[32:], sent.get_hash())
response = read("response")
assert response.destination_hash == dst
assert identity.decrypt(response.data) == b"from Gyr"
group = read("group")
assert group.destination_type == RNS.Destination.GROUP
assert group.destination_hash == RNS.Destination.hash(identity, "sample", "team")
assert Token(bytes([42])*64).decrypt(group.data) == b"group message"
PY
echo "ok    Reticulum announce, SINGLE data in both directions, GROUP, proofs, link, channel stream and resources"
