#!/bin/sh
# Real QUIC on an ephemeral loopback socket. No external service.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
. "$root/test/timeout.sh"
gyr=${1:-"$root/build/gyr"}
case "$gyr" in
    /*) ;;
    *) gyr="$PWD/$gyr" ;;
esac
# Type-check both peers even on hosts without the optional runtime.
"$gyr" check --locked --host native "$root/lib/quic/tests/quic.gyr"
if ! command -v pkg-config >/dev/null || ! pkg-config --atleast-version=3.5 openssl; then
    echo "skip quic (needs OpenSSL 3.5+ with QUIC)"
    exit 0
fi
case $(uname -s) in
    Darwin) openssl=/opt/homebrew/opt/openssl/bin/openssl ;;
    Linux) openssl=openssl ;;
    *) echo "skip quic (needs Linux or macOS)" ; exit 0 ;;
esac
if ! "$openssl" s_client -help 2>&1 | grep -q -- '-quic'; then
    echo "skip quic (needs OpenSSL CLI with QUIC)"
    exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
"$openssl" req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc \
    -days 1 -subj /CN=localhost -addext subjectAltName=DNS:localhost \
    -keyout key.pem -out cert.pem
limit=15
if [ -n "${QUIC_GENERATIONS:-}" ]; then limit=600; fi
bounded "$((limit + 15))" "$gyr" test --until "${limit}s" --locked "$root/lib/quic/tests" || exit $?
