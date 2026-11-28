#!/bin/sh
# test/hw/gpu/run.sh MOTE ROOT [SECONDS]: the particle gate (Phase 4 task
# 91, docs/gpu.md §9) on this machine's GPU. Not in the suite: it opens a
# window on the desktop (on Linux, SDL3's offscreen driver and the
# driver's headless surface) and needs a Vulkan driver.
#
#   1. test/hw/gpu/compute: doc.pdf's particle step, 100 dispatches over
#      10 000 particles on the GPU, bit for bit against the CPU.
#   2. test/hw/gpu/particles, 300 frames, frame 120 captured: the
#      particles were drawn (a count of lit pixels).
#   3. `mote prof --gpu` of the demo for SECONDS (default 20): the frame
#      rate at least 60 fps; with UPDATE=1 the frame log and the report are
#      written to test/hw/gpu/HOST.frames.log and HOST.report.txt.
#
# HOST is the host the program is built for: macos-aarch64 on a Mac,
# linux-x86_64 or linux-aarch64 on Linux (MOTE_GPU_HOST to choose; LABEL
# names the driver in the files, e.g. lavapipe, whose frame rate is a
# software rasteriser's and is recorded, not held to 60).
set -u
MOTE=${1:?usage: run.sh MOTE ROOT [SECONDS]}
ROOT=${2:?usage: run.sh MOTE ROOT [SECONDS]}
SECS=${3:-20}
case $MOTE in /*) ;; *) MOTE=$PWD/$MOTE ;; esac
case $(uname -s)-$(uname -m) in
Darwin-arm64) HOST=${MOTE_GPU_HOST:-macos-aarch64}; MIN=60 ;;
Linux-x86_64) HOST=${MOTE_GPU_HOST:-linux-x86_64}; MIN=${MIN_FPS:-0}; export SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-offscreen} ;;
Linux-aarch64) HOST=${MOTE_GPU_HOST:-linux-aarch64}; MIN=${MIN_FPS:-0}; export SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-offscreen} ;;
*) echo "gpu: skipped: no host for $(uname -s) $(uname -m)"; exit 0 ;;
esac
LABEL=${LABEL:-}
name=$HOST${LABEL:+-$LABEL}
WAKE=
case $HOST in linux-*) WAKE="--wake epoll" ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gpu.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0

# 1. the step, bit for bit
# shellcheck disable=SC2086
if "$MOTE" build --host "$HOST" $WAKE "$ROOT/test/hw/gpu/compute" -o "$tmp/compute" >"$tmp/b1" 2>&1; then
	"$tmp/compute" >"$tmp/c1" 2>&1
	rc=$?
	cat "$tmp/c1"
	[ "$rc" = 0 ] || { echo "FAIL gpu: compute exited $rc"; fail=1; }
else
	cat "$tmp/b1"; echo "FAIL gpu: test/hw/gpu/compute does not build"; fail=1
fi

# 2. the demo draws
# shellcheck disable=SC2086
if "$MOTE" build --host "$HOST" $WAKE "$ROOT/test/hw/gpu/particles" -o "$tmp/particles" >"$tmp/b2" 2>&1; then
	"$tmp/particles" 300 "$tmp/frame.ppm" >"$tmp/p2" 2>&1
	rc=$?
	if [ "$rc" != 0 ] || [ ! -s "$tmp/frame.ppm" ]; then
		cat "$tmp/p2"; echo "FAIL gpu: the demo exited $rc without its frame"; fail=1
	else
		lit=$(od -An -v -tu1 "$tmp/frame.ppm" | awk 'NR > 1 { for (i = 1; i <= NF; i++) { if ((k % 3) == 0) any = 0; if ($i > 0) any = 1; k++; if ((k % 3) == 0 && any) n++ } } END { print n + 0 }')
		echo "gpu: frame 120 of the demo: $lit lit pixels"
		[ "$lit" -gt 20000 ] || { echo "FAIL gpu: frame 120 has $lit lit pixels: the particles were not drawn"; fail=1; }
	fi
else
	cat "$tmp/b2"; echo "FAIL gpu: test/hw/gpu/particles does not build"; fail=1
fi

# 3. mote prof --gpu
# shellcheck disable=SC2086
"$MOTE" prof --gpu --host "$HOST" $WAKE "$ROOT/test/hw/gpu/particles" --until "${SECS}s" -o "$tmp/frames.log" >"$tmp/report" 2>"$tmp/err"
rc=$?
cat "$tmp/report"
if [ "$rc" != 0 ]; then
	cat "$tmp/err"; echo "FAIL gpu: mote prof --gpu exited $rc"; fail=1
else
	fps=$(sed -n 's/^frame rate: \([0-9.]*\) fps.*/\1/p' "$tmp/report")
	if [ "$MIN" -gt 0 ] && ! awk -v f="$fps" -v m="$MIN" 'BEGIN { exit !(f >= m) }'; then
		echo "FAIL gpu: $fps fps, below $MIN"; fail=1
	else
		if [ "$MIN" -gt 0 ]; then
			echo "ok   gpu: $fps fps on $name (at least $MIN)"
		else
			echo "ok   gpu: $fps fps on $name (a software driver's rate: recorded, not held to 60)"
		fi
	fi
	if [ "${UPDATE:-0}" = 1 ]; then
		cp "$tmp/frames.log" "$ROOT/test/hw/gpu/$name.frames.log"
		{
			echo "# mote prof --gpu test/hw/gpu/particles --until ${SECS}s on $(uname -sm), $(date -u +%Y-%m-%d)"
			echo "# load averages after the run: $(uptime | sed 's/.*load average[s]*: //')"
			cat "$tmp/report"
		} >"$ROOT/test/hw/gpu/$name.report.txt"
		echo "UPDATED test/hw/gpu/$name.frames.log, $name.report.txt"
	fi
fi
exit "$fail"
