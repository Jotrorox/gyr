"""One real shared RNS instance forwarding between a Gyr client and UDP."""
from pathlib import Path
import socket
import struct
import subprocess
import RNS

host = "127.0.0.1"
with socket.socket() as shared, socket.socket() as control, socket.socket(type=socket.SOCK_DGRAM) as udp:
    shared.bind((host, 0))
    control.bind((host, 0))
    udp.bind((host, 0))
    udp.settimeout(4)
    port = shared.getsockname()[1]
    config = Path("shared-instance")
    config.mkdir()
    (config/"config").write_text(f"""
[reticulum]
share_instance = Yes
shared_instance_type = tcp
shared_instance_port = {port}
instance_control_port = {control.getsockname()[1]}
enable_transport = No
[interfaces]
  [[Loopback]]
    type = UDPInterface
    enabled = Yes
    listen_ip = {host}
    listen_port = 0
    forward_ip = {host}
    forward_port = {udp.getsockname()[1]}
""")
    shared.close()
    control.close()
    stack = RNS.Reticulum(configdir=str(config.resolve()), loglevel=RNS.LOG_ERROR)
    assert stack.is_shared_instance
    interface, = [i for i in RNS.Transport.interfaces if i.name == "Loopback"]
    addr = interface.server.server_address
    Path("ports").write_bytes(struct.pack(">HH", port, udp.getsockname()[1]))
    peer = subprocess.Popen(["./shared"])
    try:
        packet = RNS.Packet(None, udp.recv(1024))
        assert packet.unpack() and packet.data == b"from Gyr\x7e\x7d"
        assert packet.destination_hash == RNS.Destination.hash(None, "gyr", "shared")
        for i in range(2):
            udp.sendto(packet.raw[:19] + bytes([126, 125, i]), addr)
        raw, endpoint = udp.recvfrom(1024)
        request = RNS.Packet(None, raw)
        assert request.unpack() and request.data == b"udp"
        assert request.destination_hash == RNS.Destination.hash(None, "gyr", "local")
        udp.sendto(raw[:19]+b"reply", endpoint)
        assert peer.wait(timeout=5) == 0
    finally:
        if peer.poll() is None:
            peer.kill()
            peer.wait()
print("ok    Reticulum shared instance over TCP, HDLC and UDPInterface")
