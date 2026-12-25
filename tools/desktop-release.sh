#!/bin/sh
# Package one [app] project, optionally signing and notarizing on macOS.
# No credentials belong in the manifest. Notarization is always opt-in.
set -eu

usage() {
	echo "usage: ${0##*/} [-s MAC_IDENTITY] [-n NOTARY_PROFILE] PROJECT HOST OUTPUT" >&2
	exit 2
}

archive_zip() {
	if command -v zip >/dev/null 2>&1; then
		zip -qr "$1" "$2"
	elif command -v bsdtar >/dev/null 2>&1; then
		bsdtar --format=zip -cf "$1" "$2"
	else
		# Windows ships bsdtar as tar. Request the format explicitly
		# so other tar implementations cannot silently write a tarball.
		tar --format=zip -cf "$1" "$2"
	fi
}

identity=
profile=
while getopts 's:n:' opt; do
	case "$opt" in
	s) identity=$OPTARG ;;
	n) profile=$OPTARG ;;
	*) usage ;;
	esac
done
shift "$((OPTIND - 1))"
[ "$#" = 3 ] || usage
project=$1
host=$2
out=$3
case $host in
macos-aarch64) ;;
windows-x86_64|linux-x86_64|linux-aarch64) [ -z "$identity$profile" ] || usage ;;
*) usage ;;
esac
[ -z "$profile" ] || [ -n "$identity" ] || usage
if [ -n "$profile" ] && [ "$identity" = - ]; then
	echo 'notarization requires a Developer ID Application signature' >&2
	exit 2
fi
if [ -n "$identity" ] && [ "$(uname -s)" != Darwin ]; then
	echo 'run distribution signing on macOS' >&2
	exit 2
fi
# Build inside a new directory. Running gyr from there lets it choose the
# bundle's display name, including any spaces. Keep all paths absolute.
project=$(CDPATH='' cd "$project" && pwd)
gyr=${GYR:-gyr}
case $0 in
*/*) if [ -z "${GYR:-}" ] && [ -x "${0%/*}/gyr" ]; then gyr=${0%/*}/gyr; fi ;;
esac
case $gyr in /*|[A-Za-z]:/*) ;; */*) gyr=$PWD/$gyr ;; esac
case $out in /*|[A-Za-z]:/*) ;; *) out=$PWD/$out ;; esac
mkdir "$out"
cd "$out"
"$gyr" build --release --bundle --host "$host" "$project"
case "$host" in
macos-aarch64)
	set -- ./*.app
	[ "$#" = 1 ] && [ -f "$1/Contents/Info.plist" ] || usage
	app=$1
	if [ -n "$identity" ]; then
		codesign --force --options runtime --timestamp --sign "$identity" "$app"
		codesign --verify --deep --strict "$app"
	fi
	if [ -n "$profile" ]; then
		ditto -c -k --keepParent "$app" submit.zip
		# Save the ID before waiting. A lost connection must not force a
		# second upload of an archive Apple has already received.
		xcrun notarytool submit submit.zip --keychain-profile "$profile" --output-format json >submission.json
		id=$(plutil -extract id raw -o - submission.json)
		[ -n "$id" ] || exit 1
		echo "Waiting for Apple submission $id"
		xcrun notarytool wait "$id" --keychain-profile "$profile" --output-format json >notarization.json
		status=$(plutil -extract status raw -o - notarization.json)
		if [ "$status" != Accepted ]; then
			echo "Apple returned $status for $id. Inspect the submission using xcrun notarytool log." >&2
			exit 1
		fi
		xcrun stapler staple "$app"
		xcrun stapler validate "$app"
		# Assess exactly what the recipient will unpack. Keep failed
		# candidates out of the release filename.
		verify=$(mktemp -d "$out/verify.XXXXXX")
		trap 'rm -rf "$verify"' EXIT
		ditto -c -k --keepParent "$app" candidate.zip
		ditto -x -k candidate.zip "$verify"
		codesign --verify --deep --strict "$verify/$app"
		xcrun stapler validate "$verify/$app"
		spctl --assess --type execute --verbose=2 "$verify/$app"
		mv candidate.zip "$host.zip"
		shasum -a 256 "$host.zip" >SHA256SUMS
		rm submit.zip
	elif [ "$(uname -s)" = Darwin ]; then
		ditto -c -k --keepParent "$app" "$host.zip"
	else
		archive_zip "$host.zip" "$app"
	fi
	;;
windows-x86_64)
	set -- ./*.dist
	[ "$#" = 1 ] && [ -d "$1" ] && [ ! -f "$1/game.exe" ] || usage
	archive_zip "$host.zip" "$1"
	;;
linux-*)
	set -- ./*.dist
	[ "$#" = 1 ] && [ -x "$1/AppRun" ] || usage
	tar -czf "$host.tar.gz" "$1"
	;;
esac
