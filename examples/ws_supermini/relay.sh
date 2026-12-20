#!/bin/sh
# A loopback-only browser test. The serial records carry unchanged TCP
# bytes. The browser and the board implement both WebSocket endpoints.
set -eu
cd "$(dirname "$0")"
exec python3 -I - "${1:?pass the SuperMini serial port}" <<'PY'
import os
import select
import socket
import sys
import termios
import time
import tty

def record(data):
    view = memoryview(len(data).to_bytes(2, 'big') + data)
    while view:
        view = view[os.write(port, view):]

def read_usb(n):
    data = bytearray()
    while len(data) < n:
        if not select.select([port], [], [], 5)[0]:
            raise TimeoutError('Incomplete USB record')
        chunk = os.read(port, n - len(data))
        if not chunk:
            raise OSError('USB disconnected')
        data.extend(chunk)
    return data

def handle(c, addr):
    c.settimeout(5)
    request = b''
    while b'\r\n\r\n' not in request:
        data = c.recv(4096)
        if not data or len(request) + len(data) > 4096:
            return
        request += data
    lines = request.split(b'\r\n')
    fields = [line.lower() for line in lines[1:]]
    if b'host: ' + addr not in fields:
        return
    if lines[0] == b'GET / HTTP/1.1':
        c.sendall(b'HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n'
                  b'Cache-Control: no-store\r\nConnection: close\r\n\r\n' + page)
        return
    if lines[0] != b'GET /echo HTTP/1.1' or b'origin: http://' + addr not in fields:
        c.sendall(b'HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n')
        return
    rx = tx = 0
    record(request)
    tx += len(request)
    try:
        while True:
            ready = select.select([c, port], [], [], 15)[0]
            if not ready:
                raise TimeoutError('Relay inactive')
            if port in ready:
                n = int.from_bytes(read_usb(2), 'big')
                if not n:
                    break
                data = read_usb(n)
                rx += n
                c.sendall(data)
            if c in ready:
                data = c.recv(4096)
                if not data:
                    break
                tx += len(data)
                record(data)
    finally:
        record(b'')
        print('USB sent %d bytes, received %d bytes' % (tx, rx), flush=True)

page = open('browser.html', 'rb').read()
port = os.open(sys.argv[1], os.O_RDWR | os.O_NOCTTY)
saved = termios.tcgetattr(port)
try:
    tty.setraw(port)
    time.sleep(0.25)
    termios.tcflush(port, termios.TCIOFLUSH)
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(3)
        addr = ('127.0.0.1:%d' % listener.getsockname()[1]).encode()
        print('http://' + addr.decode() + '/', flush=True)
        while True:
            conn, _ = listener.accept()
            with conn:
                try:
                    handle(conn, addr)
                except OSError as err:
                    print(err, file=sys.stderr, flush=True)
except KeyboardInterrupt:
    pass
finally:
    termios.tcsetattr(port, termios.TCSANOW, saved)
    os.close(port)
PY
