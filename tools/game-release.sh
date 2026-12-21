#!/bin/sh
# Build all requested targets into a new release directory. Assets live beside the game.
set -eu
project=${1:?usage: game-release.sh PROJECT OUTPUT [HOST ...]}
out=${2:?specify a new release directory}
shift 2
if [ "$#" = 0 ]; then
    set -- macos-aarch64 linux-aarch64 linux-x86_64 windows-x86_64
fi
for host do
    case $host in
        macos-aarch64|linux-aarch64|linux-x86_64|windows-x86_64) ;;
        *) echo "unsupported host $host" >&2; exit 2 ;;
    esac
done
mkdir "$out"
for host do
    dir=$out/$host
    "${GYR:-gyr}" build --release --bundle --host "$host" "$project" -o "$dir"
    tar -czf "$out/$host.tar.gz" -C "$out" "$host"
done
