#!/bin/sh
# Runs a Windows image on a Windows machine over ssh (docs/windows.md §6):
# the runner `mote run`, `mote test` and the scripts of the suite reach a
# Windows host through, as MOTE_WINDOWS (or mote.toml's [run] container):
#
#   MOTE_WINDOWS='sh /path/to/mote/test/windows/remote.sh {image}'
#
# usage: sh test/windows/remote.sh IMAGE [ARGS...]
#
# The image is copied (scp) into a directory of its own under MOTE_WIN_DIR
# (default C:\mote) as NAME.exe, run there with ARGS (each quoted for
# PowerShell, the machine's ssh shell) and its stdin, and the directory is
# removed; the run's exit status is the script's, its stdout and stderr
# the session's, byte for byte. (Not the image over the session's stdin:
# Windows's sshd hands a PowerShell child at most 64 KB of it.) A run
# stopped here (mote run's --until, ^C) is stopped there too: the trap
# below ends the image by its directory's name.
#
#   MOTE_WIN_HOST  the ssh destination (default mote-win)
#   MOTE_WIN_SSH   the ssh command (default "ssh"; e.g. "ssh -F FILE");
#                  scp is the same command with ssh replaced by scp
#   MOTE_WIN_DIR   the directory the runs go under (default C:\mote)
set -u
img=$1
shift
host=${MOTE_WIN_HOST:-mote-win}
ssh=${MOTE_WIN_SSH:-ssh}
scp=$(printf '%s' "$ssh" | sed 's/^ssh/scp/')
rdir=${MOTE_WIN_DIR:-'C:\mote'}
[ -f "$img" ] || { echo "remote.sh: no image '$img'" >&2; exit 2; }
name=${img##*/}
case $name in *.exe) ;; *) name=$name.exe ;; esac
id=run-$$-$(date +%s)
d="$rdir\\$id"

# the arguments as a Windows command line's tail, each quoted as
# CommandLineToArgvW and the C runtime read it back (in quotes when empty
# or holding a blank or a quote; a quote and the backslashes before one
# escaped), carried in base64 past ssh and PowerShell, which then start
# the image with exactly that line (PowerShell 5.1's own passing of a
# native command's arguments loses quotes)
args=""
for a in "$@"; do
	q=$(A=$a awk 'function rep(c, n,  r) { r = ""; while (n-- > 0) r = r c; return r }
BEGIN {
	s = ENVIRON["A"]
	if (s != "" && s !~ /[ \t"\n\v]/) { printf "%s", s; exit }
	out = "\""; bs = 0
	for (i = 1; i <= length(s); i++) {
		c = substr(s, i, 1)
		if (c == "\\") { bs++; continue }
		if (c == "\"") { out = out rep("\\", 2 * bs + 1) "\""; bs = 0; continue }
		out = out rep("\\", bs) c; bs = 0
	}
	printf "%s", out rep("\\", 2 * bs) "\""
}')
	args="$args${args:+ }$q"
done
args64=$(printf '%s' "$args" | base64 | tr -d '\n')

# the fast path (runner.sh start): winrun through the forwarded runner,
# built here once per version of winrun.c
if [ -n "${MOTE_WIN_PORT:-}" ]; then
	src=$(cd "$(dirname "$0")" && pwd)/winrun.c
	bin=${TMPDIR:-/tmp}/mote-winrun-$(cksum <"$src" | cut -d' ' -f1)
	if [ ! -x "$bin" ]; then
		${CC:-cc} -O2 -o "$bin.$$" "$src" && mv "$bin.$$" "$bin" || exit 2
	fi
	exec "$bin" "$MOTE_WIN_PORT" "$img" "$args"
fi

# the image in a directory of the run's name, copied whole (scp -r makes it there)
loc=$(mktemp -d "${TMPDIR:-/tmp}/mote-win.XXXXXX")
mkdir "$loc/$id" && cp "$img" "$loc/$id/$name" || { rm -rf "$loc"; exit 2; }
# shellcheck disable=SC2086
$scp -q -r -o LogLevel=ERROR "$loc/$id" "$host:$(printf '%s' "$rdir" | tr '\\' '/')/" </dev/null
up=$?
rm -rf "$loc"
[ "$up" = 0 ] || exit 2

stop() {
	# shellcheck disable=SC2086
	$ssh -o LogLevel=ERROR "$host" "Get-Process | Where-Object { \$_.Path -like '$d\\*' } | \
Stop-Process -Force; Start-Sleep -Milliseconds 200; Remove-Item -Recurse -Force '$d' \
-ErrorAction SilentlyContinue" </dev/null >/dev/null 2>&1
	exit 143
}
trap stop TERM INT HUP

# in the background so that the trap runs at once; the program's stdin is ours
exec 3<&0
# shellcheck disable=SC2086
$ssh -o LogLevel=ERROR "$host" "\$s=New-Object Diagnostics.ProcessStartInfo; \
\$s.FileName='$d\\$name'; \$s.WorkingDirectory='$d'; \$s.UseShellExecute=\$false; \
\$s.Arguments=[Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('$args64')); \
\$p=[Diagnostics.Process]::Start(\$s); \$p.WaitForExit(); \$c=\$p.ExitCode; \
Remove-Item -Recurse -Force '$d' -ErrorAction SilentlyContinue; exit \$c" <&3 &
pid=$!
exec 3<&-
wait "$pid"
code=$?
trap - TERM INT HUP
exit "$code"
