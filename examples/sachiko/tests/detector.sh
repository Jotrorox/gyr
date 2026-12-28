#!/bin/sh
# Exercise the Gyr process boundary and marked-video scoring with a fake
# classifier. No actual model, FFmpeg, Twitch, database or ML runtime.
set -u
bot=$1
root=$2
. "$root/test/timeout.sh"
if ! command -v python3 >/dev/null 2>&1; then
    echo "Skipping Sachiko worker test (python3 not found)"
    exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sachiko-detector.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM
export DEATH_MODELS_DIR="$tmp/models"
export SACHIKO_INFERENCE_HELPER="$tmp/worker.py"
mkdir -p "$DEATH_MODELS_DIR/42" || exit 1
: >"$DEATH_MODELS_DIR/42/model.onnx"
printf '%s\n' '{"input_size":224,"crop":[0.15,0.05,0.7,0.55]}' >"$DEATH_MODELS_DIR/42/model.json"
clip="$tmp/test video.mp4"
: >"$clip"
printf '%s\n' '{"deaths":[{"start":0.0,"end":2.5},{"start":10.0}]}' >"$clip.deaths.json"
cat >"$SACHIKO_INFERENCE_HELPER" <<'PY'
import os
import struct
import sys

assert sys.argv[1].endswith("/42/model.onnx")
assert sys.argv[2] == "file"
assert sys.argv[3].endswith("test video.mp4")
assert sys.argv[4:] == ["224", "0.15", "0.05", "0.7", "0.55"]
assert "DEATH_MODELS_DIR" not in os.environ
samples = [0.9, 0.9] + [0.0] * 40 + [0.8, 0.8]
for p in samples:
    sys.stdout.buffer.write(struct.pack("<d", p))
PY
bounded 15 "$bot" test-video 42 "$clip" >"$tmp/out" || exit 1
grep -q 'death at 0:00.5' "$tmp/out" || exit 1
grep -q 'death at 0:21.5' "$tmp/out" || exit 1
grep -q '2 marked deaths: 1 found, 1 missed, 1 false alarms' "$tmp/out" || exit 1
printf '%s\n' 'import sys' 'sys.stdout.buffer.write(b"bad")' >"$SACHIKO_INFERENCE_HELPER"
if bounded 15 "$bot" test-video 42 "$clip" >"$tmp/out" 2>&1; then
    echo "Truncated detector output accepted" >&2
    exit 1
fi
echo "Sachiko video worker and labels passed"
