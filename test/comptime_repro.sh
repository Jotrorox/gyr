#!/bin/sh
# Two builds of an unchanged tree produce byte-identical output and an
# identical gyr.lock, and the lock is not rewritten (same bytes, same
# mtime) when nothing changed. Runs on a copy of test/comptime so the tree
# is never touched.
#
# usage: test/comptime_repro.sh GYR SRCROOT
set -eu

# Absolute paths: the script changes directory.
case $1 in /* | [A-Za-z]:/*) gyr=$1 ;; *) gyr=$(pwd)/$1 ;; esac
root=$(cd "$2" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-repro.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM

cp -R "$root/test/comptime" "$tmp/comptime"
rm -f "$tmp/comptime/io/gyr.lock"
cd "$tmp/comptime/io"

"$gyr" check --comptime read.gyr > out1.txt
cp gyr.lock lock1
"$gyr" check --comptime read.gyr > out2.txt
cmp out1.txt out2.txt
cmp lock1 gyr.lock

# The lock written from scratch equals the one committed in the tree.
cmp gyr.lock "$root/test/comptime/io/gyr.lock"

# A run that changes nothing leaves the file alone.
# (A marker strictly newer than the lock; a rewrite would make the lock
# newer than the marker. The sleeps cover one-second timestamps.)
sleep 1
touch marker
sleep 1
"$gyr" check read.gyr > /dev/null
if [ -n "$(find gyr.lock -newer marker)" ]; then
	echo "comptime_repro: gyr.lock was rewritten although nothing changed" >&2
	exit 1
fi

# Changing a file read at compile time changes the lock, and only it.
printf 'hello, again\n' > assets/greeting.txt
"$gyr" check read.gyr > /dev/null
if cmp -s lock1 gyr.lock; then
	echo "comptime_repro: gyr.lock did not change after an input changed" >&2
	exit 1
fi

# A read outside the project fails and leaves the lock as it was.
cp gyr.lock lock2
if "$gyr" check err_outside.gyr > /dev/null 2>&1; then
	echo "comptime_repro: err_outside.gyr was accepted" >&2
	exit 1
fi
cmp lock2 gyr.lock

# The C build: the CRC case's output is byte-identical too.
cd "$tmp/comptime"
"$gyr" check --comptime --std "$root/std" crc16.gyr > c1.txt
"$gyr" check --comptime --std "$root/std" crc16.gyr > c2.txt
cmp c1.txt c2.txt
echo "comptime_repro: ok"
