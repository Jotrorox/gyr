#!/bin/sh
# Measure real project roots alongside bench/lsp.sh's synthetic file.
# GYR=build/gyr EDITS=5 bench/lsp-projects.sh
# EDITS is the number of edits of each kind per project. No speed gate.
set -eu
export LC_ALL=C
root=$(cd "$(dirname "$0")/.." && pwd -P)
cd "$root"
edits=${EDITS:-5}
case $edits in
'' | *[!0-9]* | 0*) echo "EDITS must be a positive integer" >&2; exit 2 ;;
esac
if [ -z "${GYR:-}" ]; then
	. "$root/test/meson.sh"
	meson_build "$root/build-bench" || exit 2
	GYR=$root/build-bench/gyr
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lsp-projects.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
# test/lsp.sh opens documents relative to its script. gyr lsp resolves
# the symlink to the real project, with all edits kept in the overlay.
ln -s "$root/examples" "$tmp/examples"
. "$root/test/timeout.sh"

project() {
	name=$1
	file=examples/$name/src/main.gyr
	printf '%-20s' "examples/$name"
	awk -v file="$file" -v marker="$2" -v edits="$edits" '
	function pos(line, ch) { return sprintf("{\"line\":%d,\"character\":%d}", line, ch) }
	function queries(    prefix) {
		prefix = sprintf("{\"jsonrpc\":\"2.0\",\"id\":%d,\"params\":{\"textDocument\":{\"uri\":\"$DIR/%s\"}", 3 * version, file)
		print prefix "},\"method\":\"textDocument/semanticTokens/full\"}"
		sub(/"id":[0-9]+/, "\"id\":" (3 * version + 1), prefix)
		print prefix ",\"position\":" pos(body, col) "},\"method\":\"textDocument/hover\"}"
		sub(/"id":[0-9]+/, "\"id\":" (3 * version + 2), prefix)
		print prefix ",\"range\":{\"start\":" pos(0, 0) ",\"end\":" pos(body+1, 0) "}},\"method\":\"textDocument/inlayHint\"}"
	}
	function change(line, col, len, text) {
		printf "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"$DIR/%s\",\"version\":%d},", file, ++version
		printf "\"contentChanges\":[{\"range\":{\"start\":%s,\"end\":%s},\"text\":\"%s\"}]}}\n", pos(line,col), pos(line,col+len), text
	}
	NR == 2 && /^\/\/ [A-Za-z]/ { comment = NR - 1 }
	index($0, marker) {
		body = NR - 1
		col = index($0, marker) - 1 + length(marker) - 4
		n++
	}
	END {
		if (!comment || n != 1) {
			print "Cannot locate edit sites in " file > "/dev/stderr"
			exit 2
		}
		print "# gyr: lsp"
		print "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"capabilities\":{}}}"
		print "open " file
		version = 1
		for (i = 1; i <= edits; i++) { change(comment, 3, 1, i % 10); queries() }
		# Both original literals end in zero. Keep every edited value
		# different from the baseline, including on longer runs.
		width = 1
		for (i = 1; i <= edits; i++) {
			digits = (1 + (i - 1) % 9) (i % 2 ? "" : "5")
			change(body, col + 3, width, digits)
			width = length(digits)
			queries()
		}
		# A stale result must not hide a real error or keep it after repair.
		change(body, col, 3 + width, "true")
		change(body, col, 4, substr(marker, length(marker) - 3))
		print "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"shutdown\"}"
		print "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}"
	}' "$file" >"$tmp/session.lsp"
	sh test/lsp.sh --frames "$tmp/session.lsp" >"$tmp/in"
	if ! bounded "$((60 + 20 * edits))" "$GYR" lsp --profile --std "$root/std" \
		<"$tmp/in" >"$tmp/out" 2>"$tmp/err" ||
	    ! awk -v n="$edits" '
		/"error":/ { exit 1 }
		/"result":\{"data":\[[0-9]/ { tokens++ }
		/"result":\{"contents":/ { hovers++ }
		/"result":\[/ { hints++ }
		/"severity"/ {
			if (!/"severity":1/ || !/expected f32, found bool/) exit 1
			errors += gsub(/"severity"/, "")
		}
		/"diagnostics":\[\]/ && errors { cleared = 1 }
		END { if (errors != 1 || !cleared || tokens != 2*n || hovers != 2*n || hints != 2*n) exit 1 }
	    ' "$tmp/out" ||
	    ! awk -v n="$edits" '
		/^lsp: check / {
			checks++
			if ($3 > n + 1 && $3 <= 2*n + 1 && /, 1 function rechecked$/) local_checks++
		}
		END { if (checks != 3 + 2*n || local_checks != n) exit 1 }
	    ' "$tmp/err"; then
		echo "lsp-projects.sh: unexpected checks, diagnostics or query results for $name" >&2
		cat "$tmp/err" "$tmp/out" >&2
		exit 2
	fi
	awk -v n="$edits" -v dir="$tmp" '
	/^lsp: check / {
		check = $3
		total = messages = 0
		if (check == 1) printf "%8.1f ms", $6
	}
	/^lsp: message / && check > 1 && check <= 2*n + 1 {
		total += $3
		if (++messages == 4) print total > (dir (check <= n + 1 ? "/comment" : "/body"))
	}' "$tmp/err"
	for kind in comment body; do
		sort -n "$tmp/$kind" | awk '{ a[NR] = $1 } END {
			printf "%10.1f ms", (a[int((NR+1)/2)] + a[int((NR+2)/2)]) / 2
		}'
	done
	printf '\n'
}

printf 'Median of %s edits per kind including semantic tokens, hover and hints\n' "$edits"
printf '%-20s%11s%13s%13s\n' project open comment body
project code 'ui.popup_shadow = 0.20'
project studio 'size: 38.0'
