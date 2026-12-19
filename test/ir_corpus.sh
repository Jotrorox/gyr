#!/bin/sh
# Every program the front end accepts in the golden suite (every
# `// gyr: check` case without error annotations) goes through the IR
# twice with --verify: lowered eagerly (`gyr ir --after lower`, task 11)
# and through the whole pipeline (`gyr ir`, the passes of
# docs/passes.md and async lowering, docs/async.md). Fails if one
# crashes, trips the verifier after any stage, or reports an error that
# is not "... is not supported by the IR yet" (docs/ir.md §8), "... is
# not supported by the Phase 1 async lowering" (docs/async.md §14) or a
# #[checkfree] refusal (docs/passes.md §6). So the whole corpus, not only test/ir and
# test/opt, keeps the IR and every pass honest.
#
# usage: test/ir_corpus.sh GYR ROOT

set -u
gyr=$1
root=$2
fail=0
lowered=0
passed=0
lower_refused=0
passes_refused=0
cd "$root/test" || exit 2

# run NAME ARGS...: one IR run of the current case; counts or reports it.
run() {
	stage=$1
	shift
	# shellcheck disable=SC2086
	out=$(cd "$dir" && "$gyr" ir --verify "$@" "$base" 2>&1 >/dev/null)
	rc=$?
	if [ "$rc" -eq 0 ]; then
		if [ "$stage" = lower ]; then lowered=$((lowered + 1)); else passed=$((passed + 1)); fi
	elif [ "$rc" -eq 1 ] && ! printf '%s\n' "$out" | grep ': error: ' |
		grep -v 'is not supported by the IR yet' |
		grep -v 'is not supported by the Phase 1 async lowering' |
		grep -v ': error: #\[checkfree\] fn ' >/dev/null; then
		if [ "$stage" = lower ]; then
			lower_refused=$((lower_refused + 1))
		else
			passes_refused=$((passes_refused + 1))
		fi
	else
		echo "FAIL $f ($stage, exit $rc)"
		printf '%s\n' "$out" | sed 's/^/  /' | head -n 10
		fail=1
	fi
}

for f in $(find . -name '*.gyr' -type f | sort); do
	first=$(head -n 1 "$f")
	case $first in '// gyr: check'*) ;; *) continue ;; esac
	grep -q 'error@' "$f" && continue
	args=$(printf '%s\n' "${first#// gyr: check}" |
		sed 's/--layout//; s/--roots//; s/--comptime//; s/--manifest//; s/--pins//')
	dir=${f%/*}
	base=${f##*/}
	# shellcheck disable=SC2086
	(cd "$dir" && "$gyr" check $args "$base" >/dev/null 2>&1) || continue
	# shellcheck disable=SC2086
	run lower --after lower $args
	# shellcheck disable=SC2086
	run passes $args
done
echo "ir_corpus: --after lower: $lowered lowered, $lower_refused unsupported;" \
	"every pass: $passed passed, $passes_refused unsupported or refused by #[checkfree]"
exit $fail
