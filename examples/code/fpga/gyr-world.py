"""Gyr Code's opt-in MinePGA terrain inspector. Runs in a private directory."""

import importlib.util
import math
import struct
import sys
from pathlib import Path


SIDE = 48


def make_probe(seed, spot):
    # The timestamp belongs to the consuming edge. Trace only accepted
    # bytes so the complete comparison fits in the editor's trace budget.
    position = (spot or bytes(32)).hex()
    Path("probe.sv").write_text(f"""
`timescale 1ns/1ps
module gyr_world;
  logic clk = 0, rst = 1, start = 0;
  wire valid, last, done;
  wire [7:0] data;
  integer fd;
  mc_worldgen #(.RADIUS(1)) dut(
    .clk(clk), .rst(rst), .start(start), .seed(32'd{seed}),
    .spot(256'h{position}), .spot_ok(1'b{int(bool(spot))}),
    .refresh(1'b0), .live_x(32'd0), .live_z(32'd0), .live_ok(1'b0),
    .take(1'b1), .rewind(1'b0), .g_valid(valid), .g_last(last),
    .g_done(done), .g_byte(data), .q_req(1'b0), .q_x(16'd0), .q_y(9'd0), .q_z(16'd0)
  );
  always #10 clk = ~clk;
  initial begin
    fd = $fopen("stream.txt", "w");
    if (fd == 0) $fatal(1, "Could not open world capture");
    repeat (5) @(negedge clk);
    rst = 0; start = 1;
    @(negedge clk); start = 0;
    repeat (2000000) begin
      @(posedge clk);
      if (valid) $fdisplay(fd, "%0d %08b %b", $time, data, last);
      if (done) begin $fclose(fd); $finish; end
    end
    $fatal(1, "World stream stalled");
  end
endmodule
""")


def packet_ends(data):
    offset, ends = 0, set()
    while offset < len(data):
        size = 0
        for bit in range(0, 35, 7):
            byte = data[offset]
            offset += 1
            size |= (byte & 127) << bit
            if byte < 128:
                break
        else:
            raise ValueError("Invalid packet size")
        offset += size
        if offset > len(data):
            raise ValueError("Truncated model packet")
        ends.add(offset - 1)
    return ends


def grid_cell(x, z, center, model):
    # Cell zero marks details without a spatial location, such as a
    # packet header. The remaining 1..2304 cells wrap at the 16-bit seam.
    col = model.wrap(x - 16 * center[0], 16) + 16
    row = model.wrap(z - 16 * center[1], 16) + 16
    return 1 + row * SIDE + col if 0 <= col < SIDE and 0 <= row < SIDE else 0


def block_location(offset, high, prm, chunks):
    # After each chunk template region is a 2048-byte packed nibble
    # array. Block-state and sky-light arrays have opposite X ordering.
    n, j = divmod(offset - prm["GEN_PRO_LEN"], prm["GEN_CHUNK_LEN"])
    if not 0 <= n < len(chunks):
        return None
    cx, cz = chunks[n]
    for i, key in enumerate(("CA", "CB", "CC", "CD")):
        j -= prm[f"GEN_{key}_LEN"]
        if j < 0:
            return None
        if j < 2048:
            x = ((7 - (j & 7)) if i < 2 else j & 7) * 2 + high
            y = 48 + 16 * (i & 1) + (j >> 7)
            z = (j >> 3) & 15
            return ("Block" if i < 2 else "Light", 16 * cx + x, y, 16 * cz + z)
        j -= 2048
    return None


def compare(model, seed, spot, center, details):
    reference = model.world_stream(seed, 1, spot)
    last_bytes = packet_ends(reference)
    chunks = model.ring_order(1, center)
    prm = model.load_template()[1]
    seen = set()
    errors = 0
    count, tick = 0, 0
    with open("world.vcd", "w") as trace, open("stream.txt") as stream:
        trace.write("""$timescale 1ns $end
$scope module accepted $end
$var wire 1 ! mismatch $end
$var wire 8 A g_byte $end
$var wire 8 B expected $end
$var wire 1 C g_last $end
$var wire 1 D expected_last $end
$upscope $end
$enddefinitions $end
""")
        for i, line in enumerate(stream):
            stamp, value, last = line.split()
            tick = int(stamp)
            expected = f"{reference[i]:08b}" if i < len(reference) else "xxxxxxxx"
            end = str(int(i in last_bytes))
            fail = i >= len(reference) or value != expected or last != end
            count = i + 1
            trace.write(f"#{tick}\n{int(fail)}!\nb{value} A\nb{expected} B\n{last}C\n{end}D\n")
            if not fail:
                continue
            errors += 1
            why = f"Byte {i} · {value} vs {expected}" if value != expected else f"Packet end · byte {i}"
            locations = []
            for high, pair in enumerate((slice(4, 8), slice(0, 4))):
                if value[pair] != expected[pair]:
                    pos = block_location(i, high, prm, chunks)
                    if pos:
                        category, x, y, z = pos
                        locations.append((grid_cell(x, z, center, model),
                                          f"{category} {x}, {y}, {z} · {value[pair]} vs {expected[pair]}"))
            for cell, desc in locations or [(0, why)]:
                if cell not in seen:
                    seen.add(cell)
                    details.append(("X", desc, f"Cycle {(tick + 10) // 20}", tick, cell))
        if count < len(reference):
            errors += len(reference) - count
            trace.write(f"#{tick + 20}\n1!\n")
            details.append(("X", f"Stream ended after {count} bytes", "Missing data", tick + 20, 0))
    if errors:
        return f"{errors} byte difference{'s' if errors > 1 else ''} · select to inspect"
    return f"RTL matches all {count:,} bytes and packet ends"


def player_join(model, stamp, seed, player, spot):
    # mc_play words 56..63 contain three doubles and two floats. Check the
    # same range rules as mc_worldgen before centering the preview.
    x = z = 8
    label = "Spawn"
    if spot != "spawn":
        if len(spot) != 64:
            raise ValueError("Invalid logout position in the simulation capture")
        raw = bytes.fromhex(spot)
        px, py, pz, yaw, pitch = struct.unpack(">dddff", raw)
        if model.spawn_spot(raw)[0] and all(map(math.isfinite, (px, py, pz))):
            x, z = math.floor(px), math.floor(pz)
            label = f"Saved {px:g}, {py:g}, {pz:g} · yaw {yaw:g}° · pitch {pitch:g}°"
        else:
            label = "Invalid save · spawn"
    return "join", int(stamp), int(seed), 0, x, 0, z, f"P{int(player)} · {label}", 0


def events(path, model):
    if not path.exists():
        raise ValueError("Run tb_mc_server to capture player joins and world activity")
    result = []
    with path.open() as stream:
        for i, line in enumerate(stream):
            if i >= 4096:
                break
            kind, *data = line.split()
            if kind == "join" and len(data) == 4:
                result.append(player_join(model, *data))
            elif kind in ("water", "fall") and len(data) == 8:
                result.append((kind, *map(int, data)))
            else:
                raise ValueError("Unrecognized world event record")
    if not result:
        raise ValueError("No activity recorded. Run the login, water or falling-block scenario.")
    return result


def map_rows(model, terrain, center):
    for row in range(SIDE):
        z = row - 16 + center[1] * 16
        cells = bytearray()
        for col in range(SIDE):
            x = col - 16 + center[0] * 16
            ch = terrain.chunk(x >> 4, z >> 4)
            a, b = x & 15, z & 15
            height = ch.s5[b][a]
            biome = (ch.layer >> (((b >> 2) * 4 + (a >> 2)) * 2)) & 3
            if height < 16:
                block = 16  # surface water
            else:
                block = next(v for v in (ch.block(a, y, b) for y in range(31, height - 1, -1)) if v)
            cells.extend((height + 48, biome, block))
        yield "N", cells.hex(), "", "", row + 1


def main():
    mode, root, s, x, z = sys.argv[1:]
    root = Path(root)
    seed, x, z = int(s), int(x), int(z)
    spec = importlib.util.spec_from_file_location("gen_world", root / "tools/gen_world.py")
    model = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(model)
    anchor = 0
    if mode == "world-events":
        changes = events(root / ".gyr/fpga/world-events.txt", model)
        # Event mode accepts a 1-based selection. Distant regions can be
        # replayed by clicking an off-map row to center a fresh tile.
        anchor = seed if 1 <= seed <= len(changes) else 1
        _, _, seed, _, x, _, z, _, _ = changes[anchor - 1]
    terrain = model.Terrain(seed)
    player_y = max(64, 49 + terrain.chunk(x >> 4, z >> 4).s5[z & 15][x & 15])
    spot = None if (x, z) == (8, 8) else model.pos_bytes(x + 0.5, player_y, z + 0.5, 0, 0)
    if mode == "bench":
        make_probe(seed, spot)
        return
    _, center = model.spawn_spot(spot)
    spawn_y = 49 + terrain.chunk(0, 0).s5[8][8]
    details = []
    summary = "Reference terrain · 9 chunks"
    if mode == "compare-world":
        summary = compare(model, seed, spot, center, details)
    elif mode == "world-events":
        for kind, stamp, world, tick, ex, ey, ez, arg, end in changes:
            cell = grid_cell(ex, ez, center, model) if world == seed else 0
            if kind == "join":
                details.append(("V", ("" if cell else "↗ ") + arg, f"{stamp} ns", "P", cell))
                continue
            if kind == "water":
                label = "Dry" if arg == 16 else f"Water L{arg}"
                code = "D" if arg == 16 else "W"
            else:
                label = f"Fall {ey} → {arg} · {(end - tick) % 8192} ticks"
                code = "F"
            if not cell:
                label = "↗ " + label
            details.append(("V", f"{label} · {ex}, {ey}, {ez}", f"T{tick} · {stamp} ns", code, cell))
        summary = f"{len(details)} events · violet player · blue water · amber fall"
    with open("world.tsv", "w") as out:
        print("M", seed, summary, f"{x} {z} {anchor}", spawn_y, sep="\t", file=out)
        for record in map_rows(model, terrain, center):
            print(*record, sep="\t", file=out)
        for record in details:
            print(*record, sep="\t", file=out)


if __name__ == "__main__":
    main()
