#!/bin/sh
# Two builds of an unchanged tree produce byte-identical output and an
# identical mote.lock, and the lock is not rewritten (same bytes, same
# mtime) when nothing changed. Runs on a copy of test/comptime so the tree
# is never touched.
#
# usage: test/comptime_repro.sh MOTE SRCROOT
set -eu

# Absolute paths: the script changes directory.
case $1 in /*) mote=$1 ;; *) mote=$(pwd)/$1 ;; esac
root=$(cd "$2" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-repro.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM

cp -R "$root/test/comptime" "$tmp/comptime"
rm -f "$tmp/comptime/io/mote.lock"
cd "$tmp/comptime/io"

"$mote" check --comptime read.mt > out1.txt
cp mote.lock lock1
"$mote" check --comptime read.mt > out2.txt
cmp out1.txt out2.txt
cmp lock1 mote.lock

# The lock written from scratch equals the one committed in the tree.
cmp mote.lock "$root/test/comptime/io/mote.lock"

# A run that changes nothing leaves the file alone.
# (A marker strictly newer than the lock; a rewrite would make the lock
# newer than the marker. The sleeps cover one-second timestamps.)
sleep 1
touch marker
sleep 1
"$mote" check read.mt > /dev/null
if [ -n "$(find mote.lock -newer marker)" ]; then
	echo "comptime_repro: mote.lock was rewritten although nothing changed" >&2
	exit 1
fi

# Changing a file read at compile time changes the lock, and only it.
printf 'hello, again\n' > assets/greeting.txt
"$mote" check read.mt > /dev/null
if cmp -s lock1 mote.lock; then
	echo "comptime_repro: mote.lock did not change after an input changed" >&2
	exit 1
fi

# A read outside the project fails and leaves the lock as it was.
cp mote.lock lock2
if "$mote" check err_outside.mt > /dev/null 2>&1; then
	echo "comptime_repro: err_outside.mt was accepted" >&2
	exit 1
fi
cmp lock2 mote.lock

# The C build: the CRC case's output is byte-identical too.
cd "$tmp/comptime"
"$mote" check --comptime --std "$root/std" crc16.mt > c1.txt
"$mote" check --comptime --std "$root/std" crc16.mt > c2.txt
cmp c1.txt c2.txt
echo "comptime_repro: ok"
