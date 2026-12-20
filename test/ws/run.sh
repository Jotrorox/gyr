#!/bin/sh
# sh test/ws/run.sh GYR ROOT
set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-ws.XXXXXX") || exit 2
pid=
cleanup() {
	if [ -n "$pid" ]; then
		kill "$pid" 2>/dev/null
		wait "$pid" 2>/dev/null
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# Keep the USB transport and the device-only build in the regular run.
bounded 120 "$gyr" build "$root/examples/ws_supermini" --locked -o "$tmp/supermini" || exit 1
echo "ok    ws: ESP32-C3 SuperMini firmware"

# Check simultaneous read and write readiness under backpressure.
bounded 120 "$gyr" build --host native "$root/test/ws/duplex.gyr" -o "$tmp/duplex" || exit 1
bounded 20 "$tmp/duplex" || exit 1
if [ "$(uname -s)" = Linux ]; then
	bounded 120 "$gyr" build --host native --wake epoll "$root/test/ws/duplex.gyr" -o "$tmp/duplex-epoll" || exit 1
	bounded 20 "$tmp/duplex-epoll" || exit 1
fi
echo "ok    ws: duplex, streaming and heartbeat"

echo_bin=$tmp/ws_echo
bounded 120 "$gyr" build "$root/examples/ws_echo" -o "$echo_bin" || exit 1

# Each server binds to port zero and prints its URL before accepting.
start_server() {
	: >"$tmp/url"
	"$@" >"$tmp/url" &
	pid=$!
	i=0
	while [ "$i" -lt 50 ] && kill -0 "$pid" 2>/dev/null; do
		port=$(sed -n 's|^Listening on ws://127\.0\.0\.1:\([0-9][0-9]*\)/$|\1|p' "$tmp/url")
		if [ -n "$port" ]; then return 0; fi
		sleep 0.1
		i=$((i + 1))
	done
	echo "FAIL  ws: no listening URL" >&2
	exit 1
}

finish_server() {
	reap "$pid" 10
	rc=$?
	pid=
	if [ "$rc" != 0 ]; then exit 1; fi
}

round_trip() {
	bounded 10 "$echo_bin" client "$port" "$1" >"$tmp/echo" || exit 1
	printf '%s\n' "$1" | cmp - "$tmp/echo" || exit 1
	finish_server
}

start_server "$echo_bin" server 0
round_trip "hello"
echo "ok    ws: Gyr loopback"

if ! command -v python3 >/dev/null 2>&1; then
	echo "skip  ws: independent peer requires Python 3"
	exit 0
fi
peer=$tmp/peer.py
cat >"$peer" <<'PYTHON'
"""A small independent RFC 6455 peer for the loopback example."""
import base64
import hashlib
import http.client
import os
import socket
import struct
import sys


def accept(key):
    return base64.b64encode(hashlib.sha1(
        key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
    ).digest())


def xor(data, key):
    return bytes(c ^ key[i % 4] for i, c in enumerate(data))


def header(op, n, masked):
    extended = struct.pack("!H", n) if n >= 126 else b""
    return bytes([op, (128 if masked else 0) | min(n, 126)]) + extended


def frame(op, data, masked=False):
    key = os.urandom(4) if masked else b""
    payload = xor(data, key) if masked else data
    return header(op, len(data), masked) + key + payload


def expect(stream, op, data, masked=False):
    # Check all header bits including FIN, MASK and minimal length coding.
    expected = header(op, len(data), masked)
    assert stream.read(len(expected)) == expected
    key = stream.read(4) if masked else b""
    payload = stream.read(len(data))
    assert (xor(payload, key) if masked else payload) == data


def client(port):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as conn, conn.makefile("rb") as stream:
        key = base64.b64encode(os.urandom(16))
        conn.sendall(
            b"GET / HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
            b"Connection: keep-alive, Upgrade\r\nUpgrade: websocket\r\n"
            b"Sec-WebSocket-Extensions: permessage-deflate\r\n"
            b"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n\r\n" % (port, key)
        )
        assert stream.readline().startswith(b"HTTP/1.1 101 ")
        headers = http.client.parse_headers(stream)
        assert headers["Upgrade"].lower() == "websocket"
        assert headers["Connection"].lower() == "upgrade"
        assert headers["Sec-WebSocket-Accept"] == accept(key).decode()
        assert "Sec-WebSocket-Extensions" not in headers
        # A ping between two halves of one UTF-8 character.
        conn.sendall(frame(0x01, b"\xf0\x9f", True) + frame(0x89, b"hi", True))
        expect(stream, 0x8A, b"hi")
        conn.sendall(frame(0x80, b"\x8c\x90", True))
        expect(stream, 0x81, b"\xf0\x9f\x8c\x90")
        binary = bytes(range(256)) * 16
        conn.sendall(frame(0x82, binary, True))
        expect(stream, 0x82, binary)
        conn.sendall(frame(0x88, b"\x03\xe8bye", True))
        expect(stream, 0x88, b"\x03\xe8bye")
        assert stream.read(1) == b""


def server(text):
    with socket.socket() as listener:
        listener.settimeout(5)
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
        listener.listen()
        print("Listening on ws://127.0.0.1:%d/" % port, flush=True)
        conn, _ = listener.accept()
    with conn, conn.makefile("rb") as stream:
        conn.settimeout(5)
        assert stream.readline() == b"GET / HTTP/1.1\r\n"
        headers = http.client.parse_headers(stream)
        assert headers["Host"] == "127.0.0.1:%d" % port
        assert headers["Connection"].lower() == "upgrade"
        assert headers["Upgrade"].lower() == "websocket"
        assert headers["Sec-WebSocket-Version"] == "13"
        key = headers["Sec-WebSocket-Key"].encode()
        assert len(base64.b64decode(key, validate=True)) == 16
        # The first frame can arrive in the same read as the HTTP response.
        conn.sendall(
            b"HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\n"
            b"Upgrade: websocket\r\nSec-WebSocket-Accept: " + accept(key) + b"\r\n\r\n"
            + frame(0x89, b"ping")
        )
        expect(stream, 0x81, text, True)
        expect(stream, 0x8A, b"ping", True)
        conn.sendall(frame(0x81, text))
        expect(stream, 0x88, b"\x03\xe8", True)
        conn.sendall(frame(0x88, b"\x03\xe8"))
        assert stream.read(1) == b""


if sys.argv[1] == "client":
    client(int(sys.argv[2]))
else:
    server(sys.argv[2].encode())
PYTHON

start_server "$echo_bin" server 0
bounded 10 python3 -I "$peer" client "$port" || exit 1
finish_server
echo "ok    ws: Gyr server with independent client"

# Exercise the client's extended length and masking across write boundaries.
message=$(printf 'echo %01024d' 1)
start_server python3 -I "$peer" server "$message"
round_trip "$message"
echo "ok    ws: Gyr client with independent server"
