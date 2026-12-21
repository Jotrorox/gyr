#!/bin/sh
# Two independent RNS instances over IFAC-protected pipes. No shared
# instance, network adapters, pre-existing identity or real radio needed.
set -eu
gyr=$1
root=$2
if ! python3 -c 'import RNS; assert RNS.__version__ == "1.6.2"' >/dev/null 2>&1; then
    echo "skip  Reticulum routing requires Python rns 1.6.2"
    exit 0
fi
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-reticulum-route.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --locked "$root/test/reticulum/route" -o "$tmp/relay"
cd "$tmp"
cat > peer.py <<'PY'
from pathlib import Path
from queue import Queue
from subprocess import Popen, PIPE
import sys
import time
import RNS
from RNS.Interfaces.Interface import Interface
from RNS.Stamps import stamp_value

def read(stream):
    header = stream.read(2)
    assert len(header) == 2, "peer closed without sending a frame"
    n = int.from_bytes(header, "big")
    assert 20 <= n <= 564
    payload = stream.read(n)
    assert len(payload) == n
    return payload

def write(stream, frame):
    stream.write(len(frame).to_bytes(2, "big") + frame)
    stream.flush()

class Wire(Interface):
    def __init__(self, name):
        super().__init__()
        self.name = name
        self.online = True
        self.HW_MTU = 500
        self.frames = Queue()

    def process_outgoing(self, raw):
        self.frames.put(raw)

    def send(self, stream):
        write(stream, self.frames.get(timeout=5))

    def receive(self, stream):
        RNS.Transport.inbound(read(stream), self)

def attach(name, size):
    path = Path(name)
    path.mkdir()
    (path/"config").write_text("[reticulum]\nshare_instance = No\nenable_transport = No\n[interfaces]\n")
    node = RNS.Reticulum(configdir=str(path.resolve()), loglevel=RNS.LOG_ERROR,
                         logdest=lambda line: print(line, file=sys.stderr))
    wire = Wire(name)
    node._add_interface(wire, ifac_size=size, ifac_netname=name, ifac_netkey="sample")
    return wire

def serve():
    wire = attach("east", 16)
    secret = RNS.Identity.from_bytes(bytes(range(64)))
    dst = RNS.Destination(secret, RNS.Destination.IN, RNS.Destination.SINGLE, "sample", "inbox")
    # Reuse a known valid destination stamp and request a zero-cost link.
    dst.stamp = bytes.fromhex("0000000000000000000000459d19")
    dst.stamp_value = stamp_value(dst.stamp_material(), dst.stamp)
    assert dst.stamp_value >= dst.target_value
    dst.enable_ratchets("east/keys")
    dst.enforce_ratchets()
    dst.set_link_cost(0)
    dst.set_default_app_data(b"online")
    received = Queue()
    links = Queue()
    dst.set_link_established_callback(links.put)
    dst.set_packet_callback(lambda data, packet: received.put((data, packet.hops)))
    dst.set_proof_strategy(RNS.Destination.PROVE_ALL)
    wire.receive(sys.stdin.buffer)
    wire.send(sys.stdout.buffer)
    wire.receive(sys.stdin.buffer)
    assert received.get(timeout=5) == (b"from Python", 3)
    assert dst.latest_ratchet_id is not None
    wire.send(sys.stdout.buffer)
    # Link request and proof, encrypted RTT, data, reply and close.
    wire.receive(sys.stdin.buffer)
    wire.send(sys.stdout.buffer)
    wire.receive(sys.stdin.buffer)
    link = links.get(timeout=5)
    link.set_packet_callback(lambda data, packet: received.put((data, packet.hops)))
    wire.receive(sys.stdin.buffer)
    assert received.get(timeout=5) == (b"routed", 3)
    wire.send(sys.stdout.buffer)
    RNS.Packet(link, b"reply").send()
    wire.send(sys.stdout.buffer)
    wire.receive(sys.stdin.buffer)
    wait_for(lambda: link.status == RNS.Link.CLOSED)
    wire.receive(sys.stdin.buffer)
    assert received.get(timeout=5) == (b"from Gyr", 1)
    assert dst.latest_ratchet_id is not None
    wire.send(sys.stdout.buffer)

def wait_for(predicate):
    end = time.monotonic() + 5
    while not predicate():
        assert time.monotonic() < end, "RNS callback timed out"
        time.sleep(0.01)

def client(relay, server):
    wire = attach("west", 8)

    def toward_server():
        wire.send(relay.stdin)
        write(server.stdin, read(relay.stdout))

    def toward_client():
        write(relay.stdin, read(server.stdout))
        wire.receive(relay.stdout)

    wire.tunnels_allowed = wire.wants_tunnel = True
    RNS.Transport.synthesize_tunnel(wire)
    wire.send(relay.stdin)
    wire.receive(relay.stdout)
    wait_for(lambda: wire.remote_transport is not None)
    assert wire.remote_impl == "Gyr" and wire.remote_is_tn
    assert wire.remote_dst_cost == RNS.Transport.DESTINATION_COST
    dst = RNS.Destination.hash(RNS.Identity.from_bytes(bytes(range(64))), "sample", "inbox")
    tag = bytes(range(16))
    stamp = bytes.fromhex("000000000000000000000000913f")
    assert RNS.Transport.validate_pr_stamp(stamp, dst, tag)
    RNS.Transport.request_path(dst, on_interface=wire, tag=tag, ext_payload=b"\xc1\x00"+stamp)
    toward_server()
    toward_client()
    wait_for(lambda: RNS.Transport.has_path(dst))
    assert RNS.Transport.hops_to(dst) == 3
    assert RNS.Transport.next_hop(dst) == bytes([1])*16
    assert RNS.Identity.recall_app_data(dst) == b"online"
    peer = RNS.Destination(RNS.Identity.recall(dst), RNS.Destination.OUT,
                           RNS.Destination.SINGLE, "sample", "inbox")
    sent = RNS.Packet(peer, b"from Python")
    receipt = sent.send()
    assert sent.ratchet_id is not None
    toward_server()
    toward_client()
    wait_for(lambda: receipt.get_status() == RNS.PacketReceipt.DELIVERED)
    assert receipt.proof_packet.hops == 3
    # The same two relay tables carry the link and its signed receipt.
    link = RNS.Link(peer)
    toward_server()
    toward_client()
    wait_for(lambda: link.status == RNS.Link.ACTIVE)
    toward_server()
    received = Queue()
    link.set_packet_callback(lambda data, packet: received.put((data, packet.hops)))
    receipt = RNS.Packet(link, b"routed").send()
    toward_server()
    toward_client()
    wait_for(lambda: receipt.get_status() == RNS.PacketReceipt.DELIVERED)
    toward_client()
    assert received.get(timeout=5) == (b"reply", 3)
    link.teardown()
    toward_server()
    # The second Gyr relay also originates a ratcheted datagram.
    write(server.stdin, read(relay.stdout))
    write(relay.stdin, read(server.stdout))
    # A newer announce moves the destination and rotates the ratchet.
    wire.receive(relay.stdout)
    wait_for(lambda: RNS.Transport.hops_to(dst) == 1)
    assert RNS.Identity.recall_app_data(dst) == b"moved"
    moved = RNS.Packet(peer, b"new route")
    receipt = moved.send()
    assert moved.ratchet_id is not None and moved.ratchet_id != sent.ratchet_id
    wire.send(relay.stdin)
    wire.receive(relay.stdout)
    wait_for(lambda: receipt.get_status() == RNS.PacketReceipt.DELIVERED)
    assert receipt.proof_packet.hops == 1

if len(sys.argv) > 1:
    serve()
else:
    relay = Popen(["./relay"], stdin=PIPE, stdout=PIPE)
    server = Popen([sys.executable, __file__, "server"], stdin=PIPE, stdout=PIPE)
    try:
        client(relay, server)
        assert relay.wait(timeout=5) == 0
        assert server.wait(timeout=5) == 0
        Path("success").touch()
    finally:
        for peer in (relay, server):
            if peer.poll() is None:
                peer.kill()
                peer.wait()
PY
bounded 25 python3 peer.py || exit $?
test -f success
echo "ok    Reticulum tunnel, path discovery, IFAC, ratchet rotation, three-hop delivery, routed link and proofs"
