# Browser to ESP32-C3 SuperMini over USB

The [firmware](src/main.gyr) runs the HTTP upgrade and WebSocket server in Gyr on the ESP32-C3. A [Python 3 relay](relay.sh) serves the test page on loopback and forwards the browser's WebSocket connection over the board's native USB serial port. No Wi-Fi credentials or Python packages are needed.

## Run the test

From the repository root, substitute your serial port in both commands. The first command overwrites the board's current firmware. Skip it if the test is already installed.

```sh
build/gyr flash examples/ws_supermini --port /dev/cu.usbmodem101
sh examples/ws_supermini/relay.sh /dev/cu.usbmodem101
```

Open the printed loopback URL in a browser. The page checks the greeting, a UTF-8 echo with a fresh ID, 1,025 random bytes and a clean close with status 1000 and reason `done`. Use **Run again** for another connection. Stop the relay with Ctrl-C. The firmware remains installed.

## Transport

The relay checks the local Host and Origin before forwarding `/echo`. Each direction carries the original bytes in USB records with a two-byte big-endian length and a zero-length record for EOF. The relay never generates a WebSocket handshake, frame or echo. It handles one browser at a time. The board reuses a 4096-byte buffer for HTTP headers and messages.

The firmware waits for the USB peripheral, so use the native USB connector and close other serial monitors. After an interrupted record, stop the relay, reset the board and restart the relay. This test exercises WebSocket framing over USB. It does not configure the device's TCP/IP stack or Wi-Fi radio.
