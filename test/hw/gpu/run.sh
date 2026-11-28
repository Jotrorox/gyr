#!/bin/sh
# test/hw/gpu/run.sh MOTE ROOT [SECONDS]: the particle gate (Phase 4 tasks
# 91 and 93, docs/gpu.md §9, §10.7) on this machine's GPU, on each GPU
# engine the host offers: on a Mac Metal (the default, msl) and Vulkan
# through MoltenVK (spirv), on Linux Vulkan. Not in the suite: it opens a
# window on the desktop (on Linux, SDL3's offscreen driver and the
# driver's headless surface) and needs the GPU.
#
# For each engine:
#   1. test/hw/gpu/compute: doc.pdf's particle step, 100 dispatches over
#      10 000 particles on the GPU, bit for bit against the CPU, and Lane
#      Mote's integer rules (64 cases of / % shifts wrapping and f32 to
#      int) against the same rules in plain Mote.
#   2. test/hw/gpu/particles, 300 frames, frame 120 captured: the
#      particles were drawn (a count of lit pixels).
#   3. `mote prof --gpu` of the demo for SECONDS (default 20): the frame
#      rate at least 60 fps; with UPDATE=1 the frame log and the report are
#      written to test/hw/gpu/NAME.frames.log and NAME.report.txt.
# For Metal also: the images load no Vulkan library (otool -L: no
# libvulkan, no MoltenVK), and the demo runs with the Vulkan loader hidden
# (VK_ICD_FILENAMES, VK_DRIVER_FILES and SDL_VULKAN_LIBRARY pointing
# nowhere) under DYLD_PRINT_LIBRARIES=1, whose list of every image dyld
# loaded (dlopen too) holds neither.
#
# HOST is the host the program is built for: macos-aarch64 on a Mac,
# linux-x86_64 or linux-aarch64 on Linux (MOTE_GPU_HOST to choose; ENGINES
# to run some: "msl spirv"). NAME is HOST for Vulkan (task 91's logs) and
# HOST-metal for Metal, LABEL appended (e.g. lavapipe, whose frame rate is
# a software rasteriser's and is recorded, not held to 60).
set -u
MOTE=${1:?usage: run.sh MOTE ROOT [SECONDS]}
ROOT=${2:?usage: run.sh MOTE ROOT [SECONDS]}
SECS=${3:-20}
case $MOTE in /*) ;; *) MOTE=$PWD/$MOTE ;; esac
case $(uname -s)-$(uname -m) in
Darwin-arm64) HOST=${MOTE_GPU_HOST:-macos-aarch64}; MIN=60; ENGINES=${ENGINES:-msl spirv} ;;
Linux-x86_64) HOST=${MOTE_GPU_HOST:-linux-x86_64}; MIN=${MIN_FPS:-0}; ENGINES=${ENGINES:-spirv}; export SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-offscreen} ;;
Linux-aarch64) HOST=${MOTE_GPU_HOST:-linux-aarch64}; MIN=${MIN_FPS:-0}; ENGINES=${ENGINES:-spirv}; export SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-offscreen} ;;
*) echo "gpu: skipped: no host for $(uname -s) $(uname -m)"; exit 0 ;;
esac
LABEL=${LABEL:-}
WAKE=
case $HOST in linux-*) WAKE="--wake epoll" ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gpu.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0

for eng in $ENGINES; do
	case $eng in
	msl) name=$HOST-metal ;;
	*) name=$HOST ;;
	esac
	name=$name${LABEL:+-$LABEL}
	E="--shader-engine $eng"
	echo "== gpu: engine $eng ($name)"

	# 1. the step and the integer rules, bit for bit
	# shellcheck disable=SC2086
	if "$MOTE" build --host "$HOST" $WAKE $E "$ROOT/test/hw/gpu/compute" -o "$tmp/compute" >"$tmp/b1" 2>&1; then
		"$tmp/compute" >"$tmp/c1" 2>&1
		rc=$?
		cat "$tmp/c1"
		if [ "$rc" != 0 ] || [ "$(grep -c ', 0 differ from the CPU' "$tmp/c1")" != 2 ]; then
			echo "FAIL gpu: $eng: compute exited $rc, or the GPU differs from the CPU"; fail=1
		fi
	else
		cat "$tmp/b1"; echo "FAIL gpu: $eng: test/hw/gpu/compute does not build"; fail=1
	fi

	# 2. the demo draws
	# shellcheck disable=SC2086
	if "$MOTE" build --host "$HOST" $WAKE $E "$ROOT/test/hw/gpu/particles" -o "$tmp/particles" >"$tmp/b2" 2>&1; then
		rm -f "$tmp/frame.ppm"
		"$tmp/particles" 300 "$tmp/frame.ppm" >"$tmp/p2" 2>&1
		rc=$?
		if [ "$rc" != 0 ] || [ ! -s "$tmp/frame.ppm" ]; then
			cat "$tmp/p2"; echo "FAIL gpu: $eng: the demo exited $rc without its frame"; fail=1
		else
			lit=$(od -An -v -tu1 "$tmp/frame.ppm" | awk 'NR > 1 { for (i = 1; i <= NF; i++) { if ((k % 3) == 0) any = 0; if ($i > 0) any = 1; k++; if ((k % 3) == 0 && any) n++ } } END { print n + 0 }')
			echo "gpu: $eng: frame 120 of the demo: $lit lit pixels"
			[ "$lit" -gt 20000 ] || { echo "FAIL gpu: $eng: frame 120 has $lit lit pixels: the particles were not drawn"; fail=1; }
		fi
	else
		cat "$tmp/b2"; echo "FAIL gpu: $eng: test/hw/gpu/particles does not build"; fail=1
	fi

	# Metal without Vulkan: the images' libraries, and a run with the loader hidden
	if [ "$eng" = msl ] && [ -x "$tmp/particles" ] && [ -x "$tmp/compute" ]; then
		libs=$(otool -L "$tmp/compute" "$tmp/particles" 2>&1)
		if printf '%s\n' "$libs" | grep -qi 'vulkan\|moltenvk'; then
			printf '%s\n' "$libs"; echo "FAIL gpu: msl: an image names a Vulkan library"; fail=1
		else
			echo "ok   gpu: msl: the images load $(printf '%s\n' "$libs" | grep -c 'dylib\|framework') libraries, none of them Vulkan's (otool -L)"
		fi
		rm -f "$tmp/frame.ppm"
		VK_ICD_FILENAMES=/nonexistent/icd.json VK_DRIVER_FILES=/nonexistent/icd.json \
			SDL_VULKAN_LIBRARY=/nonexistent/libvulkan.dylib DYLD_PRINT_LIBRARIES=1 \
			"$tmp/particles" 150 "$tmp/frame.ppm" >"$tmp/p3" 2>"$tmp/dyld"
		rc=$?
		loaded=$(grep -c 'dyld.*loaded' "$tmp/dyld")
		if [ "$rc" != 0 ] || [ ! -s "$tmp/frame.ppm" ]; then
			cat "$tmp/p3"; echo "FAIL gpu: msl: the demo with the Vulkan loader hidden exited $rc without its frame"; fail=1
		elif grep -qi 'vulkan\|moltenvk' "$tmp/dyld"; then
			grep -i 'vulkan\|moltenvk' "$tmp/dyld"; echo "FAIL gpu: msl: dyld loaded a Vulkan library"; fail=1
		elif [ "$loaded" -lt 10 ]; then
			head -5 "$tmp/dyld"; echo "FAIL gpu: msl: DYLD_PRINT_LIBRARIES listed $loaded images"; fail=1
		else
			echo "ok   gpu: msl: frame 120 drawn with the Vulkan loader hidden; dyld loaded $loaded images, none Vulkan's or MoltenVK's"
		fi
	fi

	# 3. mote prof --gpu
	# shellcheck disable=SC2086
	"$MOTE" prof --gpu --host "$HOST" $WAKE $E "$ROOT/test/hw/gpu/particles" --until "${SECS}s" -o "$tmp/frames.log" >"$tmp/report" 2>"$tmp/err"
	rc=$?
	cat "$tmp/report"
	if [ "$rc" != 0 ]; then
		cat "$tmp/err"; echo "FAIL gpu: $eng: mote prof --gpu exited $rc"; fail=1
	else
		fps=$(sed -n 's/^frame rate: \([0-9.]*\) fps.*/\1/p' "$tmp/report")
		if [ "$MIN" -gt 0 ] && ! awk -v f="$fps" -v m="$MIN" 'BEGIN { exit !(f >= m) }'; then
			echo "FAIL gpu: $eng: $fps fps, below $MIN"; fail=1
		elif [ "$MIN" -gt 0 ]; then
			echo "ok   gpu: $eng: $fps fps on $name (at least $MIN)"
		else
			echo "ok   gpu: $eng: $fps fps on $name (a software driver's rate: recorded, not held to 60)"
		fi
		if [ "${UPDATE:-0}" = 1 ]; then
			cp "$tmp/frames.log" "$ROOT/test/hw/gpu/$name.frames.log"
			{
				echo "# mote prof --gpu --shader-engine $eng test/hw/gpu/particles --until ${SECS}s on $(uname -sm), $(date -u +%Y-%m-%d)"
				echo "# load averages after the run: $(uptime | sed 's/.*load average[s]*: //')"
				cat "$tmp/report"
			} >"$ROOT/test/hw/gpu/$name.report.txt"
			echo "UPDATED test/hw/gpu/$name.frames.log, $name.report.txt"
		fi
	fi
done
exit "$fail"
