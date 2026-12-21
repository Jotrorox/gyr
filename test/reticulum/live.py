"""A real RNS instance with one pipe interface and no external network."""
from pathlib import Path
import random
import time
import RNS
from RNS.Buffer import RawChannelReader, RawChannelWriter

Path("config").write_text("""
[reticulum]
share_instance = No
enable_transport = No
[interfaces]
  [[Gyr]]
    type = PipeInterface
    enabled = Yes
    command = ./live
    respawn_delay = 60
""")

def wait_for(predicate, label):
    deadline = time.monotonic() + 6
    while not predicate():
        if peer.poll() not in (None, 0):
            raise RuntimeError(f"Gyr exited with {peer.returncode} during {label}")
        if time.monotonic() >= deadline:
            raise TimeoutError(label)
        time.sleep(0.01)

stack = RNS.Reticulum(configdir=str(Path.cwd()), loglevel=RNS.LOG_CRITICAL)
interface, = RNS.Transport.interfaces
peer = interface.process
try:
    trigger = RNS.Destination(None, RNS.Destination.OUT, RNS.Destination.PLAIN, "gyr", "start")
    RNS.Packet(trigger, b"start").send()
    dst = RNS.Destination.hash(RNS.Identity.from_bytes(bytes(range(64))), "sample", "inbox")
    wait_for(lambda: RNS.Transport.has_path(dst), "signed announce")
    assert RNS.Identity.recall_app_data(dst) == b"live"
    known = RNS.Identity.recall(dst)
    destination = RNS.Destination(known, RNS.Destination.OUT, RNS.Destination.SINGLE, "sample", "inbox")
    receipt = RNS.Packet(destination, b"single").send()
    wait_for(lambda: receipt.get_status() == RNS.PacketReceipt.DELIVERED, "SINGLE proof")
    assert len(receipt.proof_packet.data) == 64
    team = RNS.Destination(known, RNS.Destination.IN, RNS.Destination.GROUP, "sample", "team")
    outgoing = RNS.Destination(known, RNS.Destination.OUT, RNS.Destination.GROUP, "sample", "team")
    received = []
    team.set_packet_callback(lambda data, packet: received.append(data))
    for width in (32, 64):
        team.load_private_key(bytes([7])*width)
        outgoing.load_private_key(team.get_private_key())
        RNS.Packet(outgoing, b"*"*431).send()
        wait_for(lambda: received, "GROUP")
        assert received.pop() == b"*"*431
    link = RNS.Link(destination)
    wait_for(lambda: link.status == RNS.Link.ACTIVE, "link handshake")
    assert link.mtu == 500
    link.identify(RNS.Identity())
    value = {"hello": [b"\x7e\x7d", 3, False, None]}
    receipt = link.request("/echo", value, timeout=5)
    wait_for(lambda: receipt.get_response() is not None, "RPC")
    assert receipt.get_response() == value
    channel = link.get_channel()
    reader = RawChannelReader(7, channel)
    writer = RawChannelWriter(7, channel)
    sample = b"12345678"*1024
    assert writer.write(sample) == len(sample)
    echoed = bytearray()
    def got_echo():
        echoed.extend(reader.read(len(sample)) or b"")
        return len(echoed) >= len(sample)
    wait_for(got_echo, "stream retransmission")
    assert echoed == sample
    large = random.Random(42).randbytes(39000)*2
    answer = link.request("/large", large, timeout=5)
    wait_for(lambda: answer.get_response() is not None, "paged RPC")
    assert answer.get_response() == large
    completed = []
    transfer = RNS.Resource(b"z"*1049000, link, metadata={"n": 1}, app_flag=True,
                            callback=lambda r: completed.append(r.status))
    wait_for(lambda: completed, "split transfer")
    assert completed == [RNS.Resource.COMPLETE]
    declined = RNS.Resource(b"decline this offer", link)
    wait_for(lambda: declined.status == RNS.Resource.REJECTED, "resource rejection")
    # Exercise a second link in the opposite direction with a fixed MTU.
    interface.FIXED_MTU = True
    identity = RNS.Identity.from_bytes(bytes(range(64)))
    server = RNS.Destination(identity, RNS.Destination.IN, RNS.Destination.SINGLE, "gyr", "tests")
    incoming = []
    server.set_link_established_callback(incoming.append)
    def wide(path, data, request_id, remote_identity, requested_at):
        assert remote_identity.hash == identity.hash and data == b"*"*900
        return data
    server.register_request_handler("/wide", wide, allow=RNS.Destination.ALLOW_LIST,
                                    allowed_list=[identity.hash])
    link.teardown()
    assert peer.wait(timeout=6) == 0
    assert len(incoming) == 1 and incoming[0].mtu == interface.HW_MTU
    wait_for(lambda: incoming[0].status == RNS.Link.CLOSED, "teardown")
finally:
    if peer.poll() is None:
        peer.kill()
        peer.wait(timeout=3)
Path("live-ok").touch()
print("ok    live Python RNS pipe, discovery, SINGLE, GROUP, link, identification, stream retry, packet and resource RPC, split metadata, reverse link, MTU and close")
