#!/bin/sh
# Git dependencies (docs/deps.md §4, §5, §8), against repositories this
# script makes in a temporary directory, so nothing needs the network and
# nothing touches the real ~/.gyr (GYR_HOME points into the directory).
# Commits are made with fixed names and dates, so their ids are the same
# on every machine. Skipped (exit 0) when git is not installed.
#
# usage: test/deps.sh GYR ROOT

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
root=$(cd "$root" && pwd -P) || exit 2
if ! command -v git >/dev/null 2>&1; then
	echo "deps.sh: no git on PATH; the git dependency cases are skipped"
	exit 0
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-deps.XXXXXX") || exit 2
# the name gyr prints (macOS's /var is /private/var); a Windows C:/ name
# as it is, which pwd would turn into the shell's /c/ one
case $tmp in [A-Za-z]:/*) ;; *) tmp=$(cd "$tmp" && pwd -P) ;; esac
trap 'rm -rf "$tmp"' EXIT
fail=0
no() {
	echo "deps.sh: $*"
	fail=1
}
unset GIT
export LC_ALL=C GYR_HOME="$tmp/home"
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=gyr GIT_AUTHOR_EMAIL=gyr@example.org
export GIT_COMMITTER_NAME=gyr GIT_COMMITTER_EMAIL=gyr@example.org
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
cat >"$tmp/blink/gyr.toml" <<'EOF'
[package]
name = "blink"
version = "1.0.0"
tier = 0
EOF
cat >"$tmp/blink/src/blink.gyr" <<'EOF'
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
cat >"$tmp/app/src/main.gyr" <<'EOF'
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
	} >"$tmp/app/gyr.toml"
}
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.0" }'
cd "$tmp/app" || exit 2

# 1. A project with a path and a git dependency at a tag builds; the
#    lock records the commit, and nothing else of the machine.
if ! "$gyr" build . -o app.hex >out 2>err; then
	no "the build with a git dependency failed:"
	cat out err
fi
[ -s app.hex ] || no "no image written"
cat >want <<EOF
# gyr.lock: the dependencies and the files read at compile time, written by gyr. Do not edit.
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
cmp -s want gyr.lock || { no "gyr.lock differs:"; diff want gyr.lock; }
ls "$GYR_HOME/deps" | grep -q '^\.tmp-' && no "a .tmp- directory was left in the cache"

# 2. The second build is a cache hit (git is not started), the image is
#    the same, and gyr.lock is byte-stable and not rewritten.
cp gyr.lock lock1
cp app.hex app1.hex
sleep 1
touch marker
sleep 1
if ! GIT="$tmp/failgit" "$gyr" build . -o app.hex >out 2>err; then
	no "the second build (a cache hit) failed:"
	cat out err
fi
[ -e "$tmp/git-invoked" ] && { no "the cache hit ran git: $(cat "$tmp/git-invoked")"; rm -f "$tmp/git-invoked"; }
cmp -s lock1 gyr.lock || no "gyr.lock changed between two builds"
[ -n "$(find gyr.lock -newer marker)" ] && no "gyr.lock was rewritten although nothing changed"
cmp -s app1.hex app.hex || no "the second build made another image"

# 3. gyr check --deps: the table (the cache key depends on where the
#    repository is, so it is masked).
GIT="$tmp/failgit" "$gyr" check --deps src/main.gyr 2>&1 | sed 's/deps\/[0-9a-f]\{16\}/deps\/KEY/' >got
cat >want <<EOF
deps     2 packages
gauge    path ../gauge
blink    git ../blink tag v1.0, commit $c1, cached in GYR_HOME/deps/KEY
EOF
cmp -s want got || { no "gyr check --deps differs:"; diff want got; }

# 4. --locked with every dependency in the lock builds (from the cache).
GIT="$tmp/failgit" "$gyr" build --locked . -o app.hex >out 2>err ||
	{ no "--locked with a complete lock failed:"; cat out err; }

# 5. --locked refuses a dependency the lock does not record: a new one,
#    and one whose tag changed; without --locked the new one (a rev) is
#    fetched and recorded.
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.0" }' \
	"ring = { git = \"../blink\", rev = \"$c1\" }"
if "$gyr" build --locked . -o app.hex >out 2>err; then
	no "--locked accepted a dependency that is not in gyr.lock"
fi
grep -q "error: --locked: dependency 'ring' (git \"../blink\", rev $c1) is not in gyr.lock; run once without --locked to record it" err ||
	{ no "--locked: unexpected message:"; cat err; }
cmp -s lock1 gyr.lock || no "a refused build changed gyr.lock"
"$gyr" build . -o app.hex >out 2>err || { no "fetching a rev failed:"; cat out err; }
grep -q "^rev = \"$c1\"" gyr.lock || { no "the rev is not in gyr.lock:"; cat gyr.lock; }
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.1" }'
if "$gyr" check --locked src/main.gyr >out 2>err; then
	no "--locked accepted a changed tag"
fi
grep -q "error: --locked: dependency 'blink' (git \"../blink\", tag v1.1) is not in gyr.lock" err ||
	{ no "--locked (changed tag): unexpected message:"; cat err; }
deps 'gauge = { path = "../gauge" }' 'blink = { git = "../blink", tag = "v1.0" }'
"$gyr" build . -o app.hex >out 2>err || { no "the build after --locked failed:"; cat out err; }
cmp -s lock1 gyr.lock || { no "gyr.lock did not return to its first text:"; diff lock1 gyr.lock; }

# 6. The tag moves after the lock: a fresh fetch finds another commit and
#    is refused, leaving no cache entry; without the lock it is taken.
printf 'pub fn period() -> u8 {\n    20\n}\n' >"$tmp/blink/src/blink.gyr"
(cd "$tmp/blink" && git commit -q -am v1-fixed && git tag -f v1.0 >/dev/null 2>&1)
c2=$(git -C "$tmp/blink" rev-parse HEAD)
[ "$c1" != "$c2" ] || no "the moved tag has the same commit"
rm -rf "$GYR_HOME"
if "$gyr" build . -o app.hex >out 2>err; then
	no "a moved tag was accepted"
fi
grep -q "error: tag v1.0 of '../blink' is now commit $c2, and gyr.lock has $c1 (the tag moved since the lock was written)" err ||
	{ no "moved tag: unexpected message:"; cat err; }
[ -z "$(ls -A "$GYR_HOME/deps" 2>/dev/null)" ] || { no "the refused fetch left something in the cache:"; ls -A "$GYR_HOME/deps"; }
cmp -s lock1 gyr.lock || no "the refused build changed gyr.lock"
rm gyr.lock
"$gyr" build . -o app.hex >out 2>err || { no "the build without a lock failed:"; cat out err; }
grep -q "^commit = \"$c2\"" gyr.lock || { no "the new commit is not in gyr.lock:"; cat gyr.lock; }

# 7. Without git, a git dependency is an error that says only path
#    dependencies work; a project of path dependencies builds without it.
export GYR_HOME="$tmp/home2"
if GIT="$tmp/no-such-git" "$gyr" build . -o app.hex >out 2>err; then
	no "a git dependency built without git"
fi
grep -q "error: dependency 'blink' is fetched with git, and git cannot be run ($tmp/no-such-git: No such file or directory; GIT names another program): without git only path dependencies work" err ||
	{ no "git missing: unexpected message:"; cat err; }
deps 'gauge = { path = "../gauge" }'
sed 's/^use blink$//; s/blink.period() + //' src/main.gyr >main.tmp && mv main.tmp src/main.gyr
GIT="$tmp/no-such-git" "$gyr" build . -o app.hex >out 2>err ||
	{ no "path dependencies alone needed git:"; cat out err; }

# 8. A tag that does not exist: git's message, and no cache entry.
cat >src/main.gyr <<'EOF'
use blink

static var X: u8 = 0

fn main() -> never {
    X = blink.period()
    loop {}
}
EOF
deps 'blink = { git = "../blink", tag = "v9" }'
if "$gyr" build . -o app.hex >out 2>err; then
	no "a missing tag was fetched"
fi
grep -q "error: git could not fetch tag v9 of '../blink': " err || { no "bad tag: unexpected message:"; cat err; }
[ -z "$(ls -A "$GYR_HOME/deps" 2>/dev/null)" ] || { no "the failed fetch left something in the cache:"; ls -A "$GYR_HOME/deps"; }

# 9. A file:// URL is a URL: fetched as written, and recorded as written.
deps "blink = { git = \"file://$tmp/blink\", tag = \"v1.0\" }"
"$gyr" build . -o app.hex >out 2>err || { no "the file:// URL failed:"; cat out err; }
grep -q "^git = \"file://$tmp/blink\"" gyr.lock || { no "the URL is not in gyr.lock:"; cat gyr.lock; }
grep -q "^commit = \"$c2\"" gyr.lock || { no "the file:// fetch is not at the tag's commit:"; cat gyr.lock; }

# 10. gyr lsp never fetches: an unfetched git dependency is a diagnostic
#     at its entry in gyr.toml (and the cache stays empty).
export GYR_HOME="$tmp/home3"
sh "$root/test/lsp.sh" "$gyr" "$root" "$root/test/deps/lsp/unfetched.lsp" >lsp.out 2>&1 ||
	{ no "the gyr lsp session failed:"; cat lsp.out; }
[ -e "$GYR_HOME" ] && no "gyr lsp made the cache"

[ "$fail" -eq 0 ] && echo "deps.sh: ok"
exit "$fail"
