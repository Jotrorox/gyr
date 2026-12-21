#!/bin/sh
# Signed interface discovery in both directions. The mocked RNS services
# replace daemon globals. No interfaces, timers or stamp workers are started.
set -eu
gyr=$1
root=$2
if ! python3 -c 'import RNS; assert RNS.__version__ == "1.6.2"' >/dev/null 2>&1; then
    echo "skip  Reticulum discovery requires Python rns 1.6.2"
    exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-reticulum-discovery.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --locked "$root/test/reticulum/discovery" -o "$tmp/peer"
cd "$tmp"
python3 - <<'PY'
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
import subprocess
import RNS
from RNS.Discovery import InterfaceAnnouncer, InterfaceAnnounceHandler

network = RNS.Identity.from_bytes(bytes(range(64)))
RNS.Transport.identity = RNS.Identity.from_bytes(bytes(range(64, 128)))
RNS.Transport.network_identity = network
owner = SimpleNamespace(network_identity=network, has_network_identity=lambda: True)
with patch.object(RNS.Transport, "register_destination"), patch.object(RNS.Transport, "STAMP_DESTINATIONS", False):
    announcer = InterfaceAnnouncer(owner)
destination = announcer.discovery_destination
destination.stamp = bytes.fromhex("0000000000000000000000f5c4eb")
destination.stamp_value = RNS.Stamps.stamp_value(destination.stamp_material(), destination.stamp)
assert destination.stamp_value >= destination.target_value
interface = type("BackboneInterface", (), {})()
vars(interface).update(discovery_stamp_value=16, discovery_location=None,
                       destination_cost=23.5, pr_cost=15.8, discovery_name="--Bridge  42--",
                       discovery_latitude=42.5, discovery_longitude=-13.75,
                       discovery_height=None, discovery_lxmf_address=None,
                       reachable_on="relay.example", bind_port=4242,
                       discovery_publish_ifac=False)

def fixture_stamp(material, stamp_cost, expand_rounds):
    stamp = (0x8456).to_bytes(32, "big")
    assert RNS.Stamps.stamp_valid(stamp, stamp_cost, material)
    return stamp, RNS.Stamps.stamp_value(material, stamp)

with patch.object(RNS.Reticulum, "transport_enabled", return_value=True), \
     patch.object(RNS.Stamps, "generate_stamp", fixture_stamp):
    for name in ("public", "private"):
        interface.discovery_encrypt = name == "private"
        app = announcer.get_interface_announce_data(interface)
        packet = destination.announce(app_data=app, send=False)
        packet.pack()
        Path(name).write_bytes(packet.raw)

# Compare the raw MessagePack information before adding a stamp. These
# vectors exercise the interface-specific keys and the extended map header.
with patch.object(RNS.Reticulum, "transport_enabled", return_value=True), \
     patch.object(RNS.Stamps, "generate_stamp", return_value=(bytes(32), 0)):
    for kind in ("TCPServerInterface", "I2PInterface", "RNodeInterface",
                 "WeaveInterface", "KISSInterface", "TCPClientInterface"):
        other = type(kind, (), {})()
        vars(other).update(vars(interface))
        vars(other).update(discovery_encrypt=False, discovery_lxmf_address=bytes(range(16)),
                           discovery_publish_ifac=True, ifac_netname="radio", ifac_netkey="example",
                           connectable=True, b32="x"*52, kiss_framing=True, frequency=868000000,
                           bandwidth=125000, sf=9, cr=5, discovery_channel=5,
                           discovery_frequency=144000000, discovery_bandwidth=25000,
                           discovery_modulation="FSK")
        wire = announcer.get_interface_announce_data(other)
        Path(kind).write_bytes(wire[1:-32])

subprocess.run(["./peer"], check=True, timeout=15)
response = RNS.Packet(None, Path("response").read_bytes())
assert response.unpack() and response.destination_hash == destination.hash
assert RNS.Identity.validate_announce(response)
reply = RNS.Identity.recall_app_data(destination.hash, _no_use=True)
assert reply[0] == InterfaceAnnounceHandler.FLAG_ENCRYPTED
records = []
handler = InterfaceAnnounceHandler(callback=records.append)
with patch.object(RNS.Transport, "hops_to", return_value=1), \
     patch.object(RNS.Transport, "has_network_identity", return_value=True), \
     patch.object(RNS.Reticulum, "interface_discovery_sources", return_value=[network.hash]):
    handler.received_announce(destination.hash, network, app)
    handler.received_announce(destination.hash, network, reply)
assert len(records) == 2 and records[0]["discovery_hash"] == Path("hash").read_bytes()
result = records[1]
assert result["type"] == "BackboneInterface" and result["transport"]
assert result["impl_name"] == "Gyr" and result["name"] == "Bridge (Gyr)"
assert result["reachable_on"] == "relay.example" and result["port"] == 4242
assert result["latitude"] == 52.5 and result["longitude"] == -2.75
assert result["value"] >= 16 and result["transport_id"] == "03"*16
PY
echo "ok    Reticulum signed interface discovery, public and encrypted"
