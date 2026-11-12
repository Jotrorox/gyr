# Sourced (`. "$root/test/timeout.sh"`) by the test scripts whose commands
# talk to a FIFO, a pseudo-terminal, a socket or a peer in the background:
# a command that fails or stalls there must fail its test, never hang the
# suite (POSIX sh, no timeout(1) on macOS).
#
#   bounded SECS CMD...  runs CMD with the caller's stdin, killed after
#                        SECS seconds; its exit status, or 124 when it
#                        was killed (and a line on stderr saying so)
#   reap PID SECS        waits for the background PID at most SECS
#                        seconds, then kills it; its exit status, or 124

bounded() {
	_bs=$1
	shift
	exec 9<&0
	"$@" <&9 9<&- &
	_bp=$!
	exec 9<&-
	: >"${TMPDIR:-/tmp}/.bounded.$$.$_bp"
	(
		_bi=0
		while [ "$_bi" -lt "$_bs" ] && kill -0 "$_bp" 2>/dev/null; do
			sleep 1
			_bi=$((_bi + 1))
		done
		if kill -0 "$_bp" 2>/dev/null; then
			echo killed >"${TMPDIR:-/tmp}/.bounded.$$.$_bp"
			kill "$_bp" 2>/dev/null
		fi
	) >/dev/null 2>&1 &
	_bw=$!
	wait "$_bp"
	_brc=$?
	kill "$_bw" 2>/dev/null
	wait "$_bw" 2>/dev/null
	if [ -s "${TMPDIR:-/tmp}/.bounded.$$.$_bp" ]; then
		echo "timeout: $1 did not finish in $_bs s and was killed" >&2
		_brc=124
	fi
	rm -f "${TMPDIR:-/tmp}/.bounded.$$.$_bp"
	return "$_brc"
}

reap() {
	_rn=0
	while kill -0 "$1" 2>/dev/null && [ "$_rn" -lt "$(($2 * 10))" ]; do
		sleep 0.1
		_rn=$((_rn + 1))
	done
	if kill -0 "$1" 2>/dev/null; then
		kill "$1" 2>/dev/null
		wait "$1" 2>/dev/null
		echo "timeout: the background process $1 did not finish in $2 s and was killed" >&2
		return 124
	fi
	wait "$1"
}
