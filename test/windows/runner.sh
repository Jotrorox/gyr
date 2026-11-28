#!/bin/sh
# The fast path of test/windows/remote.sh (docs/windows.md §6.2): one ssh
# session to the Windows machine that runs test/windows/runner.ps1 and
# forwards this machine's 127.0.0.1:PORT to the runner's, so that a run
# costs a TCP connection, not an ssh session and a PowerShell (2.5 s on
# the test VM; tens of milliseconds this way).
#
#   sh test/windows/runner.sh start     prints MOTE_WIN_PORT=PORT
#   sh test/windows/runner.sh stop
#
# With MOTE_WIN_PORT in the environment, remote.sh runs through winrun.c
# (built on the spot by $CC, default cc) instead of scp and ssh. The
# session's processes, the runner and a run with them, end when it does.
#
#   MOTE_WIN_HOST, MOTE_WIN_SSH, MOTE_WIN_DIR: as remote.sh's
#   MOTE_WIN_PORT  the port, here and there (default 50731)
set -u
here=$(cd "$(dirname "$0")" && pwd)
host=${MOTE_WIN_HOST:-mote-win}
ssh=${MOTE_WIN_SSH:-ssh}
rdir=${MOTE_WIN_DIR:-'C:\mote'}
port=${MOTE_WIN_PORT:-50731}
state=${TMPDIR:-/tmp}/mote-winrun-$port

case ${1:-} in
start)
	if [ -f "$state/pid" ] && kill -0 "$(cat "$state/pid")" 2>/dev/null; then
		echo "MOTE_WIN_PORT=$port"
		exit 0
	fi
	mkdir -p "$state"
	# the script as -EncodedCommand (UTF-16LE in base64): no file to leave
	# behind and no execution policy to meet
	{
		printf '& {\n'
		cat "$here/runner.ps1"
		printf '\n} -Port %s -Dir '"'"'%s'"'"'\n' "$port" "$rdir"
	} | iconv -f UTF-8 -t UTF-16LE | base64 | tr -d '\n' >"$state/cmd"
	# shellcheck disable=SC2086
	$ssh -o LogLevel=ERROR -o ExitOnForwardFailure=yes -L "$port:127.0.0.1:$port" "$host" \
		"powershell -NoProfile -NonInteractive -EncodedCommand $(cat "$state/cmd")" \
		</dev/null >"$state/log" 2>&1 &
	echo $! >"$state/pid"
	i=0
	while [ $i -lt 60 ]; do
		grep -q 'listening' "$state/log" 2>/dev/null && { echo "MOTE_WIN_PORT=$port"; exit 0; }
		kill -0 "$(cat "$state/pid")" 2>/dev/null || break
		sleep 1
		i=$((i + 1))
	done
	echo "runner.sh: the runner did not start:" >&2
	sed 's/^/  /' "$state/log" >&2
	kill "$(cat "$state/pid")" 2>/dev/null
	rm -rf "$state"
	exit 1
	;;
stop)
	# the runner by the id it wrote (Windows's sshd leaves a closed
	# session's processes running), then the session
	# shellcheck disable=SC2086
	$ssh -o LogLevel=ERROR "$host" "\$f='$rdir\\runner-$port.pid'; if (Test-Path \$f) { \
Stop-Process -Id (Get-Content \$f) -Force -ErrorAction SilentlyContinue; Remove-Item -Force \$f }" \
		</dev/null >/dev/null 2>&1
	[ -f "$state/pid" ] && kill "$(cat "$state/pid")" 2>/dev/null
	rm -rf "$state"
	exit 0
	;;
*)
	echo "usage: sh test/windows/runner.sh start|stop" >&2
	exit 2
	;;
esac
