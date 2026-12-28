#!/bin/sh
# Exercise real TLS, WebSocket and UDP transports over loopback. No
# external account, Discord access or optional voice libraries required.
set -u
gyr=${1:?usage: run.sh GYR ROOT [peers|examples]}
root=${2:?usage: run.sh GYR ROOT [peers|examples]}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-discord.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
unset DISCORD_TOKEN DISCORD_PUBLIC_KEY DISCORD_WEBHOOK_URL DISCORD_APPLICATION_ID
suffix=
case $(uname -s) in MINGW* | MSYS* | CYGWIN*) suffix=.exe ;; esac

build() {
	bounded 300 "$gyr" build --locked "$root/$1" -o "$tmp/$2$suffix" || exit 1
}

peers() {
	for name in rest gateway oauth voice client; do
		build "lib/discord/${name}_tests" "$name"
		bounded 60 "$tmp/$name$suffix" || exit 1
		echo "ok    discord $name loopback"
	done
}

examples() {
	# Check the exact quick start in a fresh project outside the repository.
	mkdir -p "$tmp/guide/src" || exit 1
	{
		printf '[project]\nname = "quickstart"\n[target]\nhost = "native"\n'
		awk '/^```toml$/ { p=1; next } /^```$/ && p {exit} p {print}' "$root/lib/discord/README.md"
	} >"$tmp/guide/gyr.toml"
	awk '/^```gyr$/ {p=1; next} /^```$/ && p {exit} p {print}' "$root/lib/discord/README.md" >"$tmp/guide/src/main.gyr"
	bounded 300 "$gyr" build "$tmp/guide" -o "$tmp/guide-bot$suffix" || exit 1
	bounded 10 "$tmp/guide-bot$suffix" --dry-run >"$tmp/json" || exit 1
	grep -Fq '"name":"ping"' "$tmp/json" || exit 1
	echo "ok    discord guide"
	# The native providers are only loaded when running this optional app.
	bounded 180 "$gyr" check --locked "$root/examples/discord_voice" || exit 1
	bounded 180 "$gyr" check --locked "$root/examples/discord_music" || exit 1
	build examples/discord_install install
	export DISCORD_APPLICATION_ID=123456789012345678
	bounded 10 "$tmp/install$suffix" >"$tmp/url" || exit 1
	grep -Fq 'https://discord.com/oauth2/authorize?client_id=123456789012345678' "$tmp/url" || exit 1
	build examples/discord_webhook webhook
	bounded 10 "$tmp/webhook$suffix" --dry-run '@everyone' >"$tmp/json" || exit 1
	grep -Fq '"allowed_mentions":{"parse":[],"replied_user":false}' "$tmp/json" || exit 1

	for name in ping dive interactions moderation tickets; do
		build "examples/discord_$name" "$name"
		bounded 10 "$tmp/$name$suffix" --dry-run >"$tmp/json" || exit 1
		case $name in
		ping | interactions) command=ping ;;
		dive) command=dive ;;
		moderation) command=inspect ;;
		tickets) command=ticket ;;
		esac
		grep -Fq "\"name\":\"$command\"" "$tmp/json" || exit 1
		echo "ok    discord $name offline registration"
	done

	# Malformed deployment arguments must fail before loading credentials.
	bounded 10 "$tmp/ping$suffix" --sync-guild 0 2>"$tmp/error"
	[ "$?" = 2 ] && grep -q 'guild ID' "$tmp/error" || exit 1
	bounded 10 "$tmp/ping$suffix" --register-guild 18446744073709551616 2>"$tmp/error"
	[ "$?" = 2 ] && grep -q 'guild ID' "$tmp/error" || exit 1
	bounded 10 "$tmp/ping$suffix" --sync-global extra >/dev/null
	[ "$?" = 2 ] || exit 1
	bounded 10 "$tmp/ping$suffix" 2>"$tmp/error"
	[ "$?" = 1 ] && grep -q 'DISCORD_TOKEN' "$tmp/error" || exit 1
	echo "ok    discord deployment argument and credential checks"
}

case ${3:-all} in
peers) peers ;;
examples) examples ;;
all) peers && examples ;;
*) exit 2 ;;
esac
