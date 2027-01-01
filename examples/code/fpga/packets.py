"""Convert a recorded MinePGA simulation into Gyr Code packet rows.

Only run on an explicit Decode request. The project's own decoder remains
the authority for packet layouts, protocol assertions and world generation.
"""
from __future__ import annotations

import importlib.util
import math
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

MAX_BYTES = 4 << 20
MAX_FRAMES = 4096
WORLD = {0x49, 0x27, 0x60, 0x0C, 0x2E, 0x0B}
NAMES = {
    "Login": {2: "Login Success"},
    "Config": {13: "Enabled Features", 15: "Known Packs", 7: "Registry Data",
               14: "Update Tags", 3: "Finish Configuration"},
    "Play": {0x32: "Login", 0x49: "Player Position", 0x27: "Game Event",
             0x60: "Center Chunk", 0x0C: "Batch Start", 0x2E: "Chunk",
             0x0B: "Batch Finished", 0x2D: "Keep Alive", 0x7D: "Tab List",
             0x10: "Commands", 0x20: "Disconnect", 0x47: "Player Info"},
}


@dataclass
class Packet:
    offset: int
    phase: str
    data: bytes
    pid: int = -1
    fields: list = field(default_factory=list)
    errors: list = field(default_factory=list)
    expected: bytes | None = None
    mismatch: int | None = None

    def compare(self, name, reference):
        if self.data == reference:
            self.fields.append((name, f"Match · {len(reference):,} bytes"))
            return
        i = next((i for i, (a, b) in enumerate(zip(self.data, reference)) if a != b),
                 min(len(self.data), len(reference)))
        if self.mismatch is None:
            self.mismatch = i
            self.expected = reference
        actual = f"{self.data[i]:02X}" if i < len(self.data) else "end"
        wanted = f"{reference[i]:02X}" if i < len(reference) else "end"
        self.errors.append(f"{name} +{i} · expected {wanted}, got {actual}")


def read_hex(path):
    if path.stat().st_size > MAX_BYTES * 4:
        raise ValueError(f"{path.name} exceeds 16 MiB of text")
    data = bytes.fromhex(path.read_text(encoding="ascii"))
    if not data or len(data) > MAX_BYTES:
        raise ValueError("Capture must contain 1 byte to 4 MiB")
    return data


def frames(data, decoder):
    """Check framing independently so a truncated last frame stays inspectable."""
    stream = decoder.Buf(data)
    packets = []
    phase = "Login"
    while stream.left() > 0:
        if len(packets) == MAX_FRAMES:
            raise ValueError("More than 4096 packets in capture")
        offset = stream.p
        pkt = Packet(offset, phase, b"")
        packets.append(pkt)
        try:
            n = stream.varint()
            if n < 1 or n > stream.left():
                raise ValueError(f"Declared length {n}, {stream.left()} bytes remain")
            body = decoder.Buf(stream.take(n))
            pkt.data = data[offset:stream.p]
            pkt.pid = body.varint()
            if pkt.pid < 0:
                raise ValueError("Negative packet ID")
            pkt.fields.append(("Frame length", f"{n:,} B + {len(pkt.data)-n} B prefix"))
            if phase == "Config" and pkt.pid == 7:
                pkt.fields += [("Registry", body.string()), ("Entries", str(body.varint()))]
            elif phase == "Play" and pkt.pid == 0x2E:
                x, z = body.fmt(">ii")
                pkt.fields.append(("Chunk", f"x {x}   z {z}"))
            if phase == "Login":
                phase = "Config"
            elif phase == "Config" and pkt.pid == 3:
                phase = "Play"
        except (ValueError, IndexError) as error:
            pkt.errors.append(str(error))
            if not pkt.data:
                pkt.data = data[offset:]
                break
    return packets


def inspect_fields(decoder, capture, packets):
    # Associate the project's human-readable output with the frame that
    # caused it. No generated files in the user's project are modified.
    active = None
    original = decoder.frames

    def observed(data):
        nonlocal active
        for index, result in enumerate(original(data)):
            active = packets[index]
            yield result
            active = None

    def detail(*args, **kwargs):
        if active is None or len(active.fields) >= 48:
            return
        s = " ".join(str(a) for a in args)
        s = re.sub(r"^(LOGIN|CONFIG|PLAY)\s+", "", s)
        values = re.findall(r"\b(\w+)=(.*?)(?= \w+=|$)", s)
        active.fields.extend(values or [("Decoded", s)])

    decoder.frames = observed
    decoder.print = detail
    sys.argv = [decoder.__file__, str(capture)]
    try:
        decoder.main()
    except Exception as error:
        return active, str(error) or type(error).__name__
    finally:
        decoder.frames = original
    return None, ""


def compare(packets, decoder, golden):
    if golden:
        expected = frames(read_hex(golden), decoder)
        if any(p.errors for p in expected):
            raise ValueError("Invalid packet framing in packetExpected")
        for i, packet in enumerate(packets):
            packet.compare("Golden", expected[i].data if i < len(expected) else b"")
        if len(expected) > len(packets):
            packets[-1].errors.append(f"{len(expected)-len(packets)} missing packets")
        return

    # The static prefix after Login Success is provided by the ROM. The
    # world can be interleaved with asynchronous replies, so match its
    # frames separately, in order, against the independent Python model.
    header = Path("src/mc_join_rom.svh")
    rom = Path("src/mc_join_rom.hex")
    if rom.is_file() and header.is_file():
        constants = {k: int(v) for k, v in re.findall(
            r"localparam\s+int\s+(\w+)\s*=\s*(\d+)", header.read_text())}
        data = read_hex(rom)
        stop = constants["LOGIN_OFF"] + constants["LOGIN_LEN"]
        if stop > len(data):
            raise ValueError("Truncated join ROM")
        for pkt, ref in zip(packets[1:], frames(data[:stop], decoder)):
            pkt.compare("Join ROM", ref.data)

    actual = [p for p in packets if p.phase == "Play" and p.pid in WORLD]
    chunks = sum(p.pid == 0x2E for p in actual)
    radius = math.isqrt(chunks) // 2
    if not actual or (2 * radius + 1) ** 2 != chunks:
        return
    model = decoder.gen_world
    data = model.world_stream(model.DEFAULT_SEED, radius)
    expected = frames(data, decoder)
    for i, packet in enumerate(actual):
        packet.compare("World model", expected[i].data if i < len(expected) else b"")


def timestamps(capture, count):
    path = capture.with_suffix(".times")
    if not path.is_file():
        return []
    ticks = []
    with path.open(encoding="ascii") as f:
        for line in f:
            if len(line) > 22 or len(ticks) == count:
                return []
            n = int(line)
            if n < 0 or n >= 1 << 64 or (ticks and ticks[-1] > n):
                return []
            ticks.append(n)
    return ticks if len(ticks) == count else []


def row(kind, label, value, tick="", n=0):
    def clean(s):
        return " ".join(str(s).split())[:400]
    return f"{kind}\t{clean(label)}\t{clean(value)}\t{tick}\t{n}\n"


def report(out, packets, ticks, total, failure):
    # The first N rows form the packet timeline. Each points to its
    # contiguous slice of field and hex rows in the remainder of the file.
    timeline = []
    details = []
    extra = 0
    for i, p in enumerate(packets):
        def at(offset=0):
            return ticks[p.offset + offset] if ticks and offset < len(p.data) else ""

        kind = NAMES[p.phase].get(p.pid, "Invalid" if p.pid < 0 else "Unknown")
        # Include the target in the filterable timeline. A join contains
        # dozens of otherwise indistinguishable registry and chunk frames.
        subject = next((str(value).removeprefix("minecraft:") for key, value in p.fields
                        if key in ("Registry", "Chunk")), "")
        label = ("! " if p.errors else "") + f"{i+1}  {p.phase} · {kind} {subject}"
        when = f"{at() / 1e6:,.3f} µs" if ticks else f"{len(p.data):,} B"
        timeline.append(row("J", label, when, at(), len(packets) + len(details)))
        for error in p.errors:
            details.append(row("Q", "FAIL", error, at(p.mismatch or 0), 2))
        if p.pid >= 0:
            details.append(row("Q", "Packet ID", f"0x{p.pid:02X} · {kind}"))
        details.append(row("Q", "Wire size", f"{len(p.data):,} B"))
        details.append(row("Q", "Stream offset", f"{p.offset:,} B"))
        if ticks:
            end = at(len(p.data) - 1)
            details.append(row("Q", "First byte", f"{at()} ps", at()))
            details.append(row("Q", "Last byte", f"{end} ps", end))
        for key, value in p.fields:
            details.append(row("Q", key, value))
        if p.expected is not None:
            details.append(row("Q", "Expected size", f"{len(p.expected):,} B"))
        for j in range(0, len(p.data), 16):
            raw = p.data[j:j+16]
            ref = p.expected[j:j+16] if p.expected is not None else raw
            diff = ref != raw
            details.append(row("j", f"+{j:05X}", raw.hex(" ").upper(), at(j), 2 if diff else 0))
            if diff and extra < 4096:
                details.append(row("j", "Expected", ref.hex(" ").upper() or "end", at(j), 1))
                extra += 1
        if p.expected is not None and len(p.expected) > len(p.data):
            details.append(row("j", "Missing", p.expected[len(p.data):len(p.data)+16].hex(" ").upper(), "", 2))

    errors = sum(bool(p.errors) for p in packets)
    status = f"FAIL · {errors} flagged" if errors else "PASS"
    summary = f"{status} · {len(packets)} packets · {total:,} B"
    if not ticks:
        summary += " · no timing"
    with out.open("w", encoding="utf-8") as f:
        f.writelines(timeline)
        f.writelines(details)
        f.write(row("C", summary, failure, "ps" if ticks else "", int(errors == 0)))


def main():
    capture, out = map(Path, sys.argv[1:3])
    golden = Path(sys.argv[3]) if len(sys.argv) > 3 else None
    spec = importlib.util.spec_from_file_location("minepga_decoder", "tb/decode_mc_stream.py")
    decoder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(decoder)
    data = read_hex(capture)
    packets = frames(data, decoder)
    bad = next((p for p in packets if p.errors), None)
    if bad:
        failure = bad.errors[0]
    else:
        active, failure = inspect_fields(decoder, capture, packets)
        compare(packets, decoder, golden)
        if failure:
            first = next((p for p in packets if p.errors), packets[-1])
            (active or first).errors.append(failure)
    try:
        ticks = timestamps(capture, len(data))
    except (ValueError, OSError):
        ticks = []
    report(out, packets, ticks, len(data), failure)


if __name__ == "__main__":
    main()
