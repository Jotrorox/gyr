#!/bin/sh
# Scripted LSP sessions (docs/lsp.md §7): every test/lsp/*.lsp is a script
# of messages for `gyr lsp`, and its .expected the messages that come
# back. POSIX sh and awk.
#
# A script's first line is `# gyr: lsp [ARGS]`; the runner adds
# `--std ROOT/std`. Then, one per line:
#
#     # comment                  (and blank lines) skipped
#     open FILE                  textDocument/didOpen of FILE (beside the
#                                script), version 1, its text from disk
#     change FILE "OLD" "NEW"    textDocument/didChange of FILE, the next
#                                version: its text with the first OLD made
#                                NEW, sent whole (\n \t \" \\ in the quotes)
#     close FILE                 textDocument/didClose
#     bytes TEXT                 TEXT as it is, no framing (\r \n \xHH \\ in it)
#     frame TEXT                 TEXT framed, with the escapes of bytes
#     {...}                      any other line: one message, framed
#
# In messages $DIR is file:// and the script's directory. The runner
# frames each with Content-Length, runs gyr lsp from the script's
# directory, checks the frames that come back, and writes one message per
# line, with file://DIR as $DIR and file://ROOT/std as $STD, then
# "--- stderr" and stderr when there is any, then "--- exit N".
#
# usage: test/lsp.sh GYR ROOT [case.lsp | dir]...   (UPDATE=1: rewrite)
#        test/lsp.sh --frames CASE.lsp   the framed input of a case on stdout
#                                        (test/fuzz_lex.sh's seeds with CMD=lsp)

set -u
export LC_ALL=C

frames_only=
if [ "${1:-}" = --frames ]; then
	frames_only=$2
	set -- gyr "$(cd "$(dirname "$0")/.." && pwd -P)"
fi
gyr=$1
root=$(cd "$2" && pwd -P) || exit 2
shift 2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
std=$root/std
update=${UPDATE:-0}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lsp.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT

[ $# -gt 0 ] || set -- "$root/test/lsp"
[ -n "$frames_only" ] && set -- "$frames_only"
for p in "$@"; do
	if [ -d "$p" ]; then
		find "$p" -name '*.lsp' -type f
	else
		printf '%s\n' "$p"
	fi
done | sort >"$tmp/cases"

# The framed input of script $1 (run in its directory $2) on stdout.
frames() {
	awk -v BINMODE=rw -v dir="file://$2" '
	function esc(s,    out, i, c) {
		out = ""
		for (i = 1; i <= length(s); i++) {
			c = substr(s, i, 1)
			if (c == "\\") out = out "\\\\"
			else if (c == "\"") out = out "\\\""
			else if (c == "\t") out = out "\\t"
			else if (c == "\r") out = out "\\r"
			else out = out c
		}
		return out
	}
	function hexval(h,    v, i) {
		v = 0
		for (i = 1; i <= 2; i++)
			v = v * 16 + index("0123456789abcdef", tolower(substr(h, i, 1))) - 1
		return v
	}
	function unq(s,    out, i, c) {   # the inside of a quoted argument
		out = ""
		for (i = 1; i <= length(s); i++) {
			c = substr(s, i, 1)
			if (c == "\\" && i < length(s)) {
				i++
				c = substr(s, i, 1)
				if (c == "n") c = "\n"
				else if (c == "t") c = "\t"
				else if (c == "r") c = "\r"
				else if (c == "x" && i + 2 <= length(s)) {
					c = sprintf("%c", hexval(substr(s, i + 1, 2)))
					i += 2
				}
			}
			out = out c
		}
		return out
	}
	function frame(m) {
		gsub(/\$DIR/, dir, m)
		printf "Content-Length: %d\r\n\r\n%s", length(m), m
	}
	function load(f,    line, t, n) {
		t = ""
		n = 0
		while ((getline line < f) > 0) {
			t = t line "\n"
			n++
		}
		close(f)
		if (n == 0) {
			print "lsp.sh: cannot read " f > "/dev/stderr"
			exit 2
		}
		return t
	}
	function jtext(t,    out, k, lines, i) {
		k = split(t, lines, "\n")
		out = ""
		for (i = 1; i < k; i++)
			out = out esc(lines[i]) "\\n"
		return out esc(lines[k])
	}
	function doc(f) {
		return "{\"uri\":\"" dir "/" f "\""
	}
	# The quoted arguments of a change line, into q[1], q[2].
	function quoted(s,    n, i, c, cur, inq) {
		n = 0
		inq = 0
		for (i = 1; i <= length(s); i++) {
			c = substr(s, i, 1)
			if (!inq) {
				if (c == "\"") { inq = 1; cur = "" }
				continue
			}
			if (c == "\\" && i < length(s)) { cur = cur c substr(s, i + 1, 1); i++; continue }
			if (c == "\"") { q[++n] = unq(cur); inq = 0; continue }
			cur = cur c
		}
		return n
	}
	NR == 1 { next }
	/^[ \t]*(#|$)/ { next }
	$1 == "open" {
		text[$2] = load($2)
		ver[$2] = 1
		frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":" \
		      doc($2) ",\"languageId\":\"gyr\",\"version\":1,\"text\":\"" jtext(text[$2]) "\"}}}")
		next
	}
	$1 == "change" {
		if (quoted($0) != 2 || !($2 in text)) {
			print "lsp.sh: line " NR ": change FILE \"OLD\" \"NEW\" of an open FILE" > "/dev/stderr"
			exit 2
		}
		i = index(text[$2], q[1])
		if (i == 0) {
			print "lsp.sh: line " NR ": " $2 " has no \"" q[1] "\"" > "/dev/stderr"
			exit 2
		}
		text[$2] = substr(text[$2], 1, i - 1) q[2] substr(text[$2], i + length(q[1]))
		ver[$2]++
		frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":" \
		      doc($2) ",\"version\":" ver[$2] "},\"contentChanges\":[{\"text\":\"" jtext(text[$2]) "\"}]}}")
		next
	}
	$1 == "close" {
		frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\",\"params\":{\"textDocument\":" \
		      doc($2) "}}}")
		next
	}
	$1 == "frame" {
		m = unq(substr($0, index($0, "frame") + 6))
		printf "Content-Length: %d\r\n\r\n%s", length(m), m
		next
	}
	$1 == "bytes" {
		printf "%s", unq(substr($0, index($0, "bytes") + 6))
		next
	}
	{ frame($0) }
	' "$1"
}

# The framed output on stdin as one message per line. (BINMODE: Git for
# Windows' gawk reads a pipe in text mode, \r\n as \n, else.)
unframe() {
	awk -v BINMODE=rw '
	{ s = (NR == 1) ? $0 : s "\n" $0 }
	END {
		while (length(s) > 0) {
			if (substr(s, 1, 16) != "Content-Length: ") {
				print "BAD FRAME: " substr(s, 1, 60)
				exit
			}
			e = index(s, "\r\n\r\n")
			n = substr(s, 17, e - 17) + 0
			body = substr(s, e + 4, n)
			if (length(body) != n) {
				print "BAD FRAME: " n " bytes announced, " length(body) " sent"
				exit
			}
			print body
			s = substr(s, e + 4 + n)
		}
	}'
}

# A directory as a file:// URI's path: on Windows the C:/ name gyr uses
# (/C:/x, file:///C:/x), not the shell's /c/x.
upath() {
	case $(uname -s) in
	MINGW* | MSYS* | CYGWIN*) printf '/%s' "$(cygpath -m "$1")" ;;
	*) printf '%s' "$1" ;;
	esac
}
ustd=$(upath "$std")

if [ -n "$frames_only" ]; then
	d=$(cd "$(dirname "$frames_only")" && pwd -P) || exit 2
	(cd "$d" && frames "${frames_only##*/}" "$(upath "$d")")
	exit
fi

# Check that the intended edits exercised the fast paths. Compare the
# protocol separately so these counters cannot hide stale diagnostics.
profile_hits() {
	case $1 in
	session.lsp)
		grep -Eq ', [1-9][0-9]* syntax hits, [1-9][0-9]* root hits, checked$' "$2" &&
			grep -q ', reused$' "$2" ;;
	reload.lsp)
		grep -q ', reused$' "$2" ;;
	incremental.lsp)
		grep -q '^lsp: check 2 of .*, 1 function rechecked$' "$2" &&
			grep -q '^lsp: check 3 of .*, 2 functions rechecked$' "$2" &&
			grep -q '^lsp: check 15 of .*, 2 bindings and 0 functions rechecked$' "$2" &&
			[ "$(grep -c '^lsp: check ' "$2")" -eq 20 ] &&
			[ "$(grep -c ', 1 function rechecked$' "$2")" -ge 2 ] ;;
	esac
}

pass=0
fail=0
while IFS= read -r case_; do
	case $case_ in /* | [A-Za-z]:/*) ;; *) case_=$(pwd)/$case_ ;; esac
	dir=$(cd "${case_%/*}" && pwd -P)
	base=${case_##*/}
	rel=${case_#"$root"/}
	first=$(sed -n 1p "$case_")
	case $first in
	"# gyr: lsp"*) args=${first#"# gyr: lsp"} ;;
	*) echo "FAIL $rel: first line must be '# gyr: lsp [ARGS]'"; fail=$((fail + 1)); continue ;;
	esac
	udir=$(upath "$dir")
	if ! (cd "$dir" && frames "$base" "$udir") >"$tmp/in"; then
		echo "FAIL $rel: bad script"
		fail=$((fail + 1))
		continue
	fi
	# shellcheck disable=SC2086
	(cd "$dir" && exec "$gyr" lsp --std "$std" $args) <"$tmp/in" >"$tmp/out" 2>"$tmp/err"
	code=$?
	# The entire protocol stream (including the queries after a hit) must
	# match a fresh analysis. Profile separately from the golden stderr.
	case $base in
	session.lsp | files.lsp | reload.lsp | incremental.lsp)
		# shellcheck disable=SC2086
		(cd "$dir" && exec "$gyr" lsp --std "$std" --no-cache $args) <"$tmp/in" >"$tmp/cold" 2>"$tmp/cold.err"
		if [ "$?" != "$code" ] || ! cmp -s "$tmp/out" "$tmp/cold" || ! cmp -s "$tmp/err" "$tmp/cold.err"; then
			echo "FAIL $rel: cached session differs from --no-cache"
			fail=$((fail + 1))
			continue
		fi
		;;
	esac
	case $base in
	session.lsp | reload.lsp | incremental.lsp)
		# shellcheck disable=SC2086
		(cd "$dir" && exec "$gyr" lsp --std "$std" --profile $args) <"$tmp/in" >"$tmp/warm" 2>"$tmp/stats"
		if [ "$?" != "$code" ] || ! cmp -s "$tmp/out" "$tmp/warm" || ! profile_hits "$base" "$tmp/stats"; then
			echo "FAIL $rel: unexpected profile or protocol output"
			cat "$tmp/stats"
			fail=$((fail + 1))
			continue
		fi
		;;
	esac
	{
		unframe <"$tmp/out" | sed "s|file://$ustd|\$STD|g; s|file://$udir|\$DIR|g"
		if [ -s "$tmp/err" ]; then
			echo "--- stderr"
			cat "$tmp/err"
		fi
		echo "--- exit $code"
	} >"$tmp/actual"
	exp=${case_%.lsp}.expected
	if [ "$update" = 1 ]; then
		if [ ! -f "$exp" ] || ! cmp -s "$exp" "$tmp/actual"; then
			cp "$tmp/actual" "$exp"
			echo "UPDATED ${exp#"$root"/}"
		fi
		pass=$((pass + 1))
	elif [ ! -f "$exp" ]; then
		echo "FAIL $rel: missing ${exp#"$root"/} (UPDATE=1 to create)"
		fail=$((fail + 1))
	elif ! cmp -s "$exp" "$tmp/actual"; then
		echo "FAIL $rel: output differs from ${exp#"$root"/}"
		diff -u "$exp" "$tmp/actual" | sed '1,2d; s/^/  /'
		fail=$((fail + 1))
	else
		pass=$((pass + 1))
	fi
done <"$tmp/cases"
echo "lsp.sh: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
