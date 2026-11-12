#!/bin/sh
# Git dependencies (docs/deps.md §4, §5, §8), against repositories this
# script makes in a temporary directory, so nothing needs the network and
# nothing touches the real ~/.mote (MOTE_HOME points into the directory).
# Commits are made with fixed names and dates, so their ids are the same
# on every machine. Skipped (exit 0) when git is not installed.
#
# usage: test/deps.sh MOTE ROOT

set -u
mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
root=$(cd "$root" && pwd -P) || exit 2
if ! command -v git >/dev/null 2>&1; then
	echo "deps.sh: no git on PATH; the git dependency cases are skipped"
	exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-deps.XXXXXX") || exit 2
tmp=$(cd "$tmp" && pwd -P)
trap 'rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "deps.sh: $*"
	fail=1
}
unset GIT
export LC_ALL=C MOTE_HOME="$tmp/home"
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=mote GIT_AUTHOR_EMAIL=mote@example.org
export GIT_COMMITTER_NAME=mote GIT_COMMITTER_EMAIL=mote@example.org
export GIT_AUTHOR_DATE='2026-01-01T00:00:00Z' GIT_COMMITTER_DATE='2026-01-01T00:00:00Z'

# A program that fails, and says it ran: a build that starts git fails.
cat >"$tmp/failgit" <<FAKE
#!/bin/sh
echo "\$@" >>"$tmp/git-invoked"
exit 1
FAKE
chmod +x "$tmp/failgit"

# The git dependency: a package at the top of a repository, tagged v1.0.
mkdir -p "$tmp/blink/src"
cat >"$tmp/blink/mote.toml" <<'EOF'
[package]
name = "blink"
version = "1.0.0"
tier = 0
EOF
cat >"$tmp/blink/src/blink.mt" <<'EOF'
pub fn period() -> u8 {
    10
}
EOF
(cd "$tmp/blink" && git init -q . 2>/dev/null && git add -A && git commit -q -m v1 &&
	git tag v1.0 && git tag v1.1) || { echo "deps.sh: cannot make the test repository"; exit 2; }
c1=$(git -C "$tmp/blink" rev-parse HEAD)

# The path dependency, and the project.
cp -R "$root/test/deps/gauge" "$tmp/gauge"
mkdir -p "$tmp/app/src"
cat >"$tmp/app/src/main.mt" <<'EOF'
use blink
use drivers.gauge

static var X: u8 = 0

fn main() -> never {
    X = blink.period() + gauge.level()
    loop {}
}
EOF
deps() {
	{
		printf '[target]\ndevice = "attiny85"\n\n[deps]\n'
		for line in "$@"; do printf '%s\n' "$line"; done
	} >"$tmp/app/mote.toml"
}
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.0" }'
cd "$tmp/app" || exit 2

# 1. A project with a path and a git dependency at a tag builds; the
#    lock records the commit, and nothing else of the machine.
if ! "$mote" build . -o app.hex >out 2>err; then
	no "the build with a git dependency failed:"
	cat out err
fi
[ -s app.hex ] || no "no image written"
cat >want <<EOF
# mote.lock: the dependencies and the files read at compile time, written by mote. Do not edit.
version = 1

[[dep]]
name = "blink"
git = "../blink"
tag = "v1.0"
commit = "$c1"

[[dep]]
name = "gauge"
path = "../gauge"
EOF
cmp -s want mote.lock || { no "mote.lock differs:"; diff want mote.lock; }
ls "$MOTE_HOME/deps" | grep -q '^\.tmp-' && no "a .tmp- directory was left in the cache"

# 2. The second build is a cache hit (git is not started), the image is
#    the same, and mote.lock is byte-stable and not rewritten.
cp mote.lock lock1
cp app.hex app1.hex
sleep 1
touch marker
sleep 1
if ! GIT="$tmp/failgit" "$mote" build . -o app.hex >out 2>err; then
	no "the second build (a cache hit) failed:"
	cat out err
fi
[ -e "$tmp/git-invoked" ] && { no "the cache hit ran git: $(cat "$tmp/git-invoked")"; rm -f "$tmp/git-invoked"; }
cmp -s lock1 mote.lock || no "mote.lock changed between two builds"
[ -n "$(find mote.lock -newer marker)" ] && no "mote.lock was rewritten although nothing changed"
cmp -s app1.hex app.hex || no "the second build made another image"

# 3. mote check --deps: the table (the cache key depends on where the
#    repository is, so it is masked).
GIT="$tmp/failgit" "$mote" check --deps src/main.mt 2>&1 | sed 's/deps\/[0-9a-f]\{16\}/deps\/KEY/' >got
cat >want <<EOF
deps     2 packages
gauge    path ../gauge
blink    git ../blink tag v1.0, commit $c1, cached in MOTE_HOME/deps/KEY
EOF
cmp -s want got || { no "mote check --deps differs:"; diff want got; }

# 4. --locked with every dependency in the lock builds (from the cache).
GIT="$tmp/failgit" "$mote" build --locked . -o app.hex >out 2>err ||
	{ no "--locked with a complete lock failed:"; cat out err; }

# 5. --locked refuses a dependency the lock does not record: a new one,
#    and one whose tag changed; without --locked the new one (a rev) is
#    fetched and recorded.
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.0" }' \
	"ring = { git = \"../blink\", rev = \"$c1\" }"
if "$mote" build --locked . -o app.hex >out 2>err; then
	no "--locked accepted a dependency that is not in mote.lock"
fi
grep -q "error: --locked: dependency 'ring' (git \"../blink\", rev $c1) is not in mote.lock; run once without --locked to record it" err ||
	{ no "--locked: unexpected message:"; cat err; }
cmp -s lock1 mote.lock || no "a refused build changed mote.lock"
"$mote" build . -o app.hex >out 2>err || { no "fetching a rev failed:"; cat out err; }
grep -q "^rev = \"$c1\"" mote.lock || { no "the rev is not in mote.lock:"; cat mote.lock; }
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.1" }'
if "$mote" check --locked src/main.mt >out 2>err; then
	no "--locked accepted a changed tag"
fi
grep -q "error: --locked: dependency 'blink' (git \"../blink\", tag v1.1) is not in mote.lock" err ||
	{ no "--locked (changed tag): unexpected message:"; cat err; }
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.0" }'
"$mote" build . -o app.hex >out 2>err || { no "the build after --locked failed:"; cat out err; }
cmp -s lock1 mote.lock || { no "mote.lock did not return to its first text:"; diff lock1 mote.lock; }

# 6. The tag moves after the lock: a fresh fetch finds another commit and
#    is refused, leaving no cache entry; without the lock it is taken.
printf 'pub fn period() -> u8 {\n    20\n}\n' >"$tmp/blink/src/blink.mt"
(cd "$tmp/blink" && git commit -q -am v1-fixed && git tag -f v1.0 >/dev/null 2>&1)
c2=$(git -C "$tmp/blink" rev-parse HEAD)
[ "$c1" != "$c2" ] || no "the moved tag has the same commit"
rm -rf "$MOTE_HOME"
if "$mote" build . -o app.hex >out 2>err; then
	no "a moved tag was accepted"
fi
grep -q "error: tag v1.0 of '../blink' is now commit $c2, and mote.lock has $c1 (the tag moved since the lock was written)" err ||
	{ no "moved tag: unexpected message:"; cat err; }
[ -z "$(ls -A "$MOTE_HOME/deps" 2>/dev/null)" ] || { no "the refused fetch left something in the cache:"; ls -A "$MOTE_HOME/deps"; }
cmp -s lock1 mote.lock || no "the refused build changed mote.lock"
rm mote.lock
"$mote" build . -o app.hex >out 2>err || { no "the build without a lock failed:"; cat out err; }
grep -q "^commit = \"$c2\"" mote.lock || { no "the new commit is not in mote.lock:"; cat mote.lock; }

# 7. Without git, a git dependency is an error that says only path
#    dependencies work; a project of path dependencies builds without it.
export MOTE_HOME="$tmp/home2"
if GIT="$tmp/no-such-git" "$mote" build . -o app.hex >out 2>err; then
	no "a git dependency built without git"
fi
grep -q "error: dependency 'blink' is fetched with git, and git cannot be run ($tmp/no-such-git: No such file or directory; GIT names another program): without git only path dependencies work" err ||
	{ no "git missing: unexpected message:"; cat err; }
deps 'gauge = { path = "../gauge" }'
sed 's/^use blink$//; s/blink.period() + //' src/main.mt >main.tmp && mv main.tmp src/main.mt
GIT="$tmp/no-such-git" "$mote" build . -o app.hex >out 2>err ||
	{ no "path dependencies alone needed git:"; cat out err; }

# 8. A tag that does not exist: git's message, and no cache entry.
cat >src/main.mt <<'EOF'
use blink

static var X: u8 = 0

fn main() -> never {
    X = blink.period()
    loop {}
}
EOF
deps 'blink = { git = "../blink", tag = "v9" }'
if "$mote" build . -o app.hex >out 2>err; then
	no "a missing tag was fetched"
fi
grep -q "error: git could not fetch tag v9 of '../blink': " err || { no "bad tag: unexpected message:"; cat err; }
[ -z "$(ls -A "$MOTE_HOME/deps" 2>/dev/null)" ] || { no "the failed fetch left something in the cache:"; ls -A "$MOTE_HOME/deps"; }

# 9. A file:// URL is a URL: fetched as written, and recorded as written.
deps "blink = { git = \"file://$tmp/blink\", tag = \"v1.0\" }"
"$mote" build . -o app.hex >out 2>err || { no "the file:// URL failed:"; cat out err; }
grep -q "^git = \"file://$tmp/blink\"" mote.lock || { no "the URL is not in mote.lock:"; cat mote.lock; }
grep -q "^commit = \"$c2\"" mote.lock || { no "the file:// fetch is not at the tag's commit:"; cat mote.lock; }

# 10. mote lsp never fetches: an unfetched git dependency is a diagnostic
#     at its entry in mote.toml (and the cache stays empty).
export MOTE_HOME="$tmp/home3"
sh "$root/test/lsp.sh" "$mote" "$root" "$root/test/deps/lsp/unfetched.lsp" >lsp.out 2>&1 ||
	{ no "the mote lsp session failed:"; cat lsp.out; }
[ -e "$MOTE_HOME" ] && no "mote lsp made the cache"

[ "$fail" -eq 0 ] && echo "deps.sh: ok"
exit "$fail"
