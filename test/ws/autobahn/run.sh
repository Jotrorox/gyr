#!/bin/sh
# Optional localhost interoperability run. See README.md for prerequisites.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd) || exit 2
. "$root/test/timeout.sh"
gyr=${1:-"$root/build/gyr"}
py=${PYTHON2:-python2.7}
limit=${TIMEOUT:-1800}
case $limit in ''|*[!0-9]*|0) echo 'TIMEOUT must be a positive number of seconds' >&2; exit 2 ;; esac
case ${WS_DEFLATE:-0} in
0) unset WS_DEFLATE ;;
1) export WS_DEFLATE ;;
*) echo 'WS_DEFLATE must be 0 or 1' >&2; exit 2 ;;
esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-autobahn.XXXXXX") || exit 2
pid=
cleanup() {
	if [ -n "$pid" ]; then
		kill "$pid" 2>/dev/null || :
		wait "$pid" 2>/dev/null || :
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
reports=$tmp
if [ -n "${REPORT_DIR:-}" ]; then
	mkdir -p "$REPORT_DIR" || exit 2
	reports=$(mktemp -d "$REPORT_DIR/run.XXXXXX") || exit 2
	echo "Autobahn reports in $reports"
fi

# Use the same factories as wstest, with an explicit loopback-only
# listener and OS-assigned port. No HTTP report server is needed.
cat >"$tmp/suite.py" <<'PY'
from __future__ import print_function
import json, os, sys
from collections import Counter
from autobahntestsuite import fuzzing as f

mode, path = sys.argv[1:3]
spec = dict(cases=os.getenv("CASES", "*").split(","), outdir=path)
cases = f.CaseSet(f.CaseSetname, f.CaseBasename, f.Cases, f.CaseCategories, f.CaseSubCategories)
expected = cases.parseSpecCases(spec)
if not expected or set(expected) - set(cases.CasesById):
    sys.exit("Empty or invalid CASES selection")
if mode == "count":
    print("Autobahn Testsuite", f.autobahntestsuite.version, file=sys.stderr)
    print(len(expected))
elif mode == "serve":
    # The factory needs a valid URL before listenTCP selects a port.
    spec["url"] = "ws://127.0.0.1"
    factory = f.FuzzingServerFactory(spec)
    listener = f.reactor.listenTCP(0, factory, interface="127.0.0.1")
    factory.externalPort = factory.port = listener.getHost().port
    print("port", factory.port)
    f.reactor.run()
elif mode == "connect":
    spec["servers"] = [dict(agent="Gyr", url="ws://127.0.0.1:" + sys.argv[3])]
    f.startClient(spec)
    f.reactor.run()
elif mode == "check":
    bad = False
    # Only a plain run may decline compression tests.
    optional = () if "WS_DEFLATE" in os.environ else ("12.", "13.")
    for role in ["server", "client"]:
        data = json.load(open(os.path.join(path, role, "index.json")))["Gyr"]
        if set(data) != set(expected):
            print(role, "unexpected or missing cases", sorted(set(data) ^ set(expected)))
            bad = True
        print("Gyr", role, len(data), "cases", Counter(c["behavior"] for c in data.values()))
        for k, c in sorted(data.items()):
            result = c["behavior"]
            close = c["behaviorClose"]
            if result == "UNIMPLEMENTED" and k.startswith(optional) and close == "OK":
                continue
            if result not in ("OK", "INFORMATIONAL") or close not in ("OK", "INFORMATIONAL"):
                print(role, k, result, close)
                bad = True
    sys.exit(int(bad))
PY
count=$(bounded 30 "$py" "$tmp/suite.py" count "$reports") || exit 1
bounded 120 "$gyr" build "$root/test/ws/autobahn/peer.gyr" -o "$tmp/peer" || exit 1
start() {
	: >"$tmp/ready"
	"$@" >"$tmp/ready" &
	pid=$!
	i=0
	while [ "$i" -lt 300 ] && kill -0 "$pid" 2>/dev/null; do
		port=$(sed -n 's/^port \([0-9][0-9]*\)$/\1/p' "$tmp/ready")
		if [ -n "$port" ]; then return 0; fi
		sleep 0.1
		i=$((i + 1))
	done
	echo "Autobahn: listener did not start" >&2
	exit 1
}
finish() {
	reap "$pid" 30
	status=$?
	pid=
	[ "$status" = 0 ] || exit 1
}

echo "Running $count cases against the Gyr server"
start "$tmp/peer" "$count"
bounded "$limit" "$py" -u "$tmp/suite.py" connect "$reports/server" "$port" >"$reports/server.log" || exit 1
finish
echo "Running $count cases against the Gyr client"
start "$py" -u "$tmp/suite.py" serve "$reports/client"
bounded "$limit" "$tmp/peer" "$count" "$port" || exit 1
finish
cp "$tmp/ready" "$reports/client.log" || exit 1
bounded 30 "$py" "$tmp/suite.py" check "$reports" || exit 1
