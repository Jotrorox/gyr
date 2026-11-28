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

# the arguments as PowerShell's single-quoted strings ('' for a ')
args=""
for a in "$@"; do
	q=$(printf '%s' "$a" | sed "s/'/''/g")
	args="$args '$q'"
done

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
$ssh -o LogLevel=ERROR "$host" "Set-Location '$d'; & '.\\$name'$args; \$c=\$LASTEXITCODE; \
Set-Location '$rdir'; Remove-Item -Recurse -Force '$d' -ErrorAction SilentlyContinue; exit \$c" <&3 &
pid=$!
exec 3<&-
wait "$pid"
code=$?
trap - TERM INT HUP
exit "$code"
