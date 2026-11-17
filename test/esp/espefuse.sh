#!/bin/sh
# An optional cross-check of mote fuse against Espressif's espefuse
# (docs/esp.md §14.7):
#
#  1. every field of esptool's espefuse/efuse_defs/esp32c3.yaml against
#     `mote fuse --table --target esp32c3`, both ways: name, block, first
#     bit, width, the WR_DIS and RD_DIS bits, and a kind that fits its type;
#  2. each block's read address, words and protect bits against
#     espefuse/efuse/esp32c3/mem_definition.py, the RS code on every block
#     but BLOCK0, and the key purposes against fields.py's KEY_PURPOSES;
#  3. the fixtures test/fuse/*.efuse decoded by `espefuse.py --virt summary
#     --format json`, a read-only command, run on a copy of the fixture laid
#     out as espefuse's virtual eFuse file (the register window, byte for
#     byte reversed), against `mote fuse --read --from`: every field both
#     show, raw (espefuse's calibration values are scaled, so those are
#     left out), and whether each is readable and writable.
#
# It burns nothing, not even espefuse's virtual eFuse: no burn command of
# espefuse appears here. The suite does not need esptool: without it this
# skips, saying why, and exits 0.
#
# usage: test/esp/espefuse.sh MOTE ROOT
#        (ESPEFUSE: espefuse.py, default the one on PATH; the Python that has
#        the esptool modules is taken from its first line)
set -u
mote=$1
root=$(cd "$2" && pwd)
case $mote in /*) ;; *) mote=$PWD/$mote ;; esac
tool=${ESPEFUSE:-}
if [ -z "$tool" ]; then
	for t in espefuse.py espefuse; do
		command -v "$t" >/dev/null 2>&1 && { tool=$(command -v "$t"); break; }
	done
fi
if [ -z "$tool" ] || [ ! -x "$tool" ]; then
	echo "espefuse.sh: skipped: espefuse.py is not installed (the suite needs none; test_fuse and test/fuse.sh check the table and the decoding against numbers worked out from esp32c3.yaml)"
	exit 0
fi
py=$(sed -n '1s/^#! *//p' "$tool")
case $py in
*python*) ;;
*) py=python3 ;;
esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-espefuse.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
cd "$root" || exit 2
"$mote" fuse --table --target esp32c3 >"$tmp/table.txt" 2>&1 || { echo "espefuse.sh: mote fuse --table failed"; cat "$tmp/table.txt"; exit 1; }

# the checker, in Python because espefuse is (run isolated: -I)
cat >"$tmp/check.py" <<'EOF'
import json, os, sys
import espefuse
from espefuse.efuse.esp32c3 import mem_definition, fields
import yaml

mode, args = sys.argv[1], sys.argv[2:]
bad = []
def no(s):
    bad.append(s)

def mote_table(path):
    blocks, flds, purposes, sect = [], {}, {}, None
    for line in open(path):
        if line.startswith(('blocks:', 'fields:', 'purposes:')):
            sect = line.split(':')[0]
            continue
        t = line.split()
        if not t or t[0] == 'name':
            continue
        nb = lambda s: None if s == '-' else int(s)
        if sect == 'blocks':
            blocks.append((t[0], int(t[1], 16), int(t[2]), nb(t[3]), nb(t[4]), t[5] == 'rs'))
        elif sect == 'fields':
            flds[t[0]] = (int(t[1]), int(t[2]), int(t[3]), t[4], nb(t[5]), nb(t[6]))
        elif sect == 'purposes':
            purposes[t[1]] = int(t[0])
    return blocks, flds, purposes

if mode == 'table':
    blocks, flds, purposes = mote_table(args[0])
    d = os.path.join(os.path.dirname(espefuse.__file__), 'efuse_defs', 'esp32c3.yaml')
    y = yaml.safe_load(open(d))['EFUSES']
    for n, f in y.items():
        if n not in flds:
            no('esp32c3.yaml has %s, mote does not' % n)
            continue
        blk, bit, width, kind, wr, rd = flds[n]
        if (blk, bit, width, wr, rd) != (f['blk'], f['start'], f['len'], f['wr_dis'], f['rd_dis']):
            no('%s: mote has block %d bit %d width %d wr %s rd %s; esp32c3.yaml %d %d %d %s %s' %
               (n, blk, bit, width, wr, rd, f['blk'], f['start'], f['len'], f['wr_dis'], f['rd_dis']))
        t = f['type']
        ok = {'bool': t == 'bool', 'uint': t.startswith('uint'), 'parity': t.startswith('uint'),
              'purpose': t == 'uint:4', 'bytes': t.startswith('bytes'), 'mac': t == 'bytes:6'}.get(kind)
        if not ok:
            no('%s: mote reads it as %s, esp32c3.yaml types it %s' % (n, kind, t))
    for n in flds:
        if n not in y:
            no('mote has %s, esp32c3.yaml does not' % n)
    B = mem_definition.EfuseDefineBlocks.BLOCKS
    if len(B) != len(blocks):
        no('mem_definition.py has %d blocks, mote %d' % (len(B), len(blocks)))
    for (name, alias, idx, rd_addr, wr_addr, wp, rp, ln, kp), m in zip(B, blocks):
        want = ('BLOCK%d' % idx, rd_addr, ln, wp, rp, idx != 0)
        if (m[0] in [name] + alias, m[1], m[2], m[3], m[4], m[5]) != (True,) + want[1:]:
            no('block %s: mote has %s, mem_definition.py %s' % (name, m, want))
    kpd = {p[0]: p[1] for p in fields.EfuseKeyPurposeField.KEY_PURPOSES}
    if kpd != purposes:
        no('key purposes: mote %s, fields.py %s' % (purposes, kpd))
    print('%d fields, %d blocks, %d purposes' % (len(y), len(B), len(kpd)))

elif mode == 'virt':   # a mote dump as espefuse's virtual eFuse file
    src, dst = args
    off = {0: 0x2c, 1: 0x44}
    mem = bytearray(mem_definition.EfuseDefineRegisters.EFUSE_MEM_SIZE)
    base = mem_definition.EfuseDefineRegisters.DR_REG_EFUSE_BASE
    B = {b[2]: b[3] - base for b in mem_definition.EfuseDefineBlocks.BLOCKS}
    for line in open(src):
        t = line.split()
        if not t or t[0].startswith('#'):
            continue
        o = B[int(t[0][5:])]
        for k, w in enumerate(t[1:]):
            a = o + 4 * k
            mem[len(mem) - a - 4:len(mem) - a] = int(w, 16).to_bytes(4, 'big')
    open(dst, 'wb').write(mem)

elif mode == 'decode':   # espefuse's json against mote's --read
    js, rd = args
    e = json.load(open(js))
    d = os.path.join(os.path.dirname(espefuse.__file__), 'efuse_defs', 'esp32c3.yaml')
    y = yaml.safe_load(open(d))['EFUSES']
    m, sect = {}, None
    for line in open(rd):
        if line.startswith(('fields:', 'keys:', 'security:', 'blocks:')):
            sect = line.split(':')[0]
            continue
        t = line.split()
        if sect != 'fields' or not t or t[0] == 'name':
            continue
        # docs/esp.md §14.3's columns: the value from column 55, padded to
        # 24 (a longer one is a byte string, one token), then the flags in
        # five, then the description
        n, width = t[0], int(t[3])
        rest = line.rstrip('\n')[55:]
        if len(rest) > 24 and rest[24] != ' ':
            text = rest.split(' ')[0]
            at = len(text) + 1
        else:
            text, at = rest[:24].rstrip(), 25
        flags = rest[at:at + 5].split()
        m[n] = (width, text.split(' ')[0], 'wp' in flags, 'rp' in flags)
    compared = 0
    for n, f in e.items():
        if n not in m:
            continue
        width, val, wp, rp = m[n]
        if f['readable'] == rp:
            no('%s: espefuse says readable %s, mote %s' % (n, f['readable'], not rp))
        if f['writeable'] == wp:
            no('%s: espefuse says writeable %s, mote %s' % (n, f['writeable'], not wp))
        if f.get('category') == 'calibration' or not f['readable']:
            continue
        v = f['value']
        t = y[n]['type'] if n in y else ''
        if isinstance(v, bool):
            ok = int(val) == int(v)
        elif isinstance(v, int):
            ok = int(val, 0) == v
        elif t == 'bytes:6':
            ok = v.split(' ')[0] == val
        elif t.startswith('bytes'):
            ok = v.replace(' ', '').startswith(val)
        else:   # a name: a key purpose, or a value of the field's dict
            dct = y.get(n, {}).get('dict') or ''
            names = eval(dct) if dct else {}
            num = int(val, 0)
            purp = {p[1]: p[0] for p in fields.EfuseKeyPurposeField.KEY_PURPOSES}
            ok = v == names.get(num, purp.get(num) if n.startswith('KEY_PURPOSE') else None)
        if not ok:
            no('%s: espefuse reads %r, mote %s' % (n, v, val))
        compared += 1
    print('%d fields compared' % compared)

for b in bad:
    print('espefuse.sh: ' + b)
sys.exit(1 if bad else 0)
EOF

"$py" -I "$tmp/check.py" table "$tmp/table.txt" >"$tmp/out" 2>&1 || fail=1
sed 's/^/espefuse.sh: table: /' "$tmp/out"
for f in fresh secure; do
	"$py" -I "$tmp/check.py" virt "test/fuse/$f.efuse" "$tmp/$f.bin" || { echo "espefuse.sh: cannot lay out $f.efuse"; fail=1; continue; }
	if ! "$tool" --chip esp32c3 --virt --path-efuse-file "$tmp/$f.bin" summary --format json \
		--file "$tmp/$f.json" >"$tmp/$f.log" 2>&1; then
		echo "espefuse.sh: espefuse.py summary failed on $f.efuse:"
		cat "$tmp/$f.log"
		fail=1
		continue
	fi
	"$mote" fuse --read --target esp32c3 --from "test/fuse/$f.efuse" >"$tmp/$f.txt" 2>&1 ||
		{ echo "espefuse.sh: mote fuse --read failed on $f.efuse"; fail=1; continue; }
	"$py" -I "$tmp/check.py" decode "$tmp/$f.json" "$tmp/$f.txt" >"$tmp/out" 2>&1 || fail=1
	sed "s/^/espefuse.sh: $f.efuse: /" "$tmp/out"
done
ver=$("$py" -I -c 'import esptool; print("esptool " + esptool.__version__)' 2>/dev/null)
[ $fail = 0 ] && echo "espefuse.sh: ok ($ver)"
exit $fail
