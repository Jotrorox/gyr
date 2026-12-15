#!/bin/sh
# Copies into this directory the headers of ESP-IDF and of the pico-sdk
# that run.sh reads: the closure of the #include directives of the runs in
# config.sh, as `gyr cparse --deps` reports it, and each repository's
# licence. Not run by the suite: the result is committed. POSIX sh, git.
#
# usage: test/cparse/vendor/fetch.sh GYR
# env:   ESP_IDF_DIR, PICO_SDK_DIR   checkouts to copy from instead of
#        cloning the tags of config.sh (their HEAD must be the commit
#        named there)

set -eu

[ $# -eq 1 ] || { echo "usage: fetch.sh GYR" >&2; exit 2; }
case $1 in /* | [A-Za-z]:/*) gyr=$1 ;; *) gyr=$(pwd)/$1 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
. "$here/config.sh"

work=$(mktemp -d "${TMPDIR:-/tmp}/cparse-vendor.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"

if [ -n "${PICO_SDK_DIR:-}" ]; then
	ln -s "$PICO_SDK_DIR" pico-sdk
else
	git clone -q --depth 1 --branch "$PICO_SDK_TAG" "$PICO_SDK_URL" pico-sdk
fi
if [ -n "${ESP_IDF_DIR:-}" ]; then
	ln -s "$ESP_IDF_DIR" esp-idf
else
	# the headers are all under components/: no blob of anything else
	git clone -q --depth 1 --branch "$ESP_IDF_TAG" --filter=blob:none --sparse "$ESP_IDF_URL" esp-idf
	git -C esp-idf sparse-checkout set components
fi
for r in "pico-sdk $PICO_SDK_COMMIT" "esp-idf $ESP_IDF_COMMIT"; do
	set -- $r
	head=$(git -C "$1/" rev-parse HEAD)
	[ "$head" = "$2" ] || { echo "fetch.sh: $1 is at $head, config.sh names $2" >&2; exit 1; }
done

# copy REPO ARGS...: every file of REPO that `gyr cparse ARGS` reads
copy() {
	repo=$1
	shift
	"$gyr" cparse "$@" --deps >"$work/files" || { echo "fetch.sh: gyr cparse failed on $repo" >&2; exit 1; }
	n=0
	while IFS= read -r f; do
		case $f in
		"$repo"/*)
			mkdir -p "$here/${f%/*}"
			cp "$f" "$here/$f"
			n=$((n + 1))
			;;
		esac
	done <"$work/files"
	echo "$repo: $n files"
}

rm -rf "$here/esp-idf" "$here/pico-sdk"
# shellcheck disable=SC2046
copy esp-idf $(esp_args esp-idf "$here/hand/esp-idf")
# shellcheck disable=SC2046
copy pico-sdk $(pico_args pico-sdk "$here/hand/pico-sdk" rp2040)
# shellcheck disable=SC2046
copy pico-sdk $(pico_args pico-sdk "$here/hand/pico-sdk" rp2350)
cp esp-idf/LICENSE "$here/esp-idf/LICENSE"
cp pico-sdk/LICENSE.TXT "$here/pico-sdk/LICENSE.TXT"
