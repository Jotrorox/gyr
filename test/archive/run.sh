#!/bin/sh
# Check both directions against independent implementations, including
# non-seekable ZIP output and the two common long-name extensions to TAR.
set -eu
gyr=$1
root=$2
if ! python3 -c 'import tarfile, zipfile, zlib' >/dev/null 2>&1; then
    echo "skip  archive interoperability requires python3 with zlib"
    exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-archive.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$gyr" build --locked "$root/test/archive" -o "$tmp/repack"
cd "$tmp"
python3 - <<'PY'
import io, stat, subprocess, tarfile, zipfile

class Pipe(io.BytesIO):
    def seek(self, *args):
        raise io.UnsupportedOperation()

entries = [
    ("bin/", None),
    ("bin/tool", bytes(range(256)) * 300),
    ("empty", b""),
    ("assets/" + "a" * 140 + "-é", b"hello\0world"),
]

# Force a ZIP64 central directory and offsets in a small fixture.
limit = zipfile.ZIP64_LIMIT
zipfile.ZIP64_LIMIT = 256
stream = Pipe()
with zipfile.ZipFile(stream, "w") as z:
    z.comment = b"bundle"
    for name, data in entries:
        item = zipfile.ZipInfo(name, (2023, 11, 14, 22, 13, 20))
        item.create_system = 3
        item.external_attr = ((stat.S_IFDIR if data is None else stat.S_IFREG) | 0o755) << 16
        item.comment = b"entry"
        item.compress_type = zipfile.ZIP_DEFLATED if data else zipfile.ZIP_STORED
        item.file_size = len(data or b"")
        with z.open(item, "w", force_zip64=(name == "empty")) as member:
            member.write(data or b"")
zipfile.ZIP64_LIMIT = limit
with open("in.zip", "wb") as dest:
    dest.write(stream.getvalue())

for path, kind in [("in.tar", tarfile.PAX_FORMAT), ("gnu.tar", tarfile.GNU_FORMAT)]:
    with tarfile.open(path, "w", format=kind) as t:
        for name, data in entries:
            item = tarfile.TarInfo("./" + name)
            item.type = tarfile.DIRTYPE if data is None else tarfile.REGTYPE
            item.mtime = 1700000000
            item.mode = 0o755
            item.size = len(data or b"")
            t.addfile(item, io.BytesIO(data or b""))

subprocess.run(["./repack"], check=True, timeout=30)
with zipfile.ZipFile("wide.zip") as z:
    assert z.read("a") == b"ZIP64"
with zipfile.ZipFile("out.zip") as z:
    assert z.testzip() is None
    assert z.namelist() == [name for name, data in entries]
    for name, data in entries:
        item = z.getinfo(name)
        assert item.is_dir() == (data is None)
        assert item.external_attr >> 16 & 0o777 == 0o755
        assert item.date_time == (2023, 11, 14, 22, 13, 20)
        assert item.compress_type == (zipfile.ZIP_DEFLATED if data else zipfile.ZIP_STORED)
        assert z.read(item) == (data or b"")
for path in ("out.tar", "gnu-out.tar"):
    with tarfile.open(path) as t:
        assert t.getnames() == [name.rstrip("/") for name, data in entries]
        for item, (_, data) in zip(t.getmembers(), entries):
            assert item.mode == 0o755 and item.mtime == 1700000000
            assert item.isdir() if data is None else t.extractfile(item).read() == data
PY
echo "ok    ZIP and TAR interoperability"
