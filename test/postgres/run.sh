#!/bin/sh
# sh test/postgres/run.sh GYR ROOT
# Run the driver against a new, loopback-only cluster. PG_BINDIR may
# name an installation whose server tools aren't on PATH.
set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-postgres.XXXXXX") || exit 2
data=$tmp/data
cleanup() {
	if [ -f "$data/postmaster.pid" ]; then
		bounded 15 "$bin/pg_ctl" -D "$data" -m immediate -w -t 10 stop >/dev/null || return 1
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# Compile the complete client even on machines without a server.
bounded 180 "$gyr" build --locked "$root/lib/postgres/integration" -o "$tmp/client" || exit 1

bin=${PG_BINDIR:-}
if [ -z "$bin" ]; then
	if command -v initdb >/dev/null 2>&1; then
		bin=$(dirname "$(command -v initdb)")
	elif command -v pg_config >/dev/null 2>&1; then
		bin=$(pg_config --bindir)
	fi
	if [ -z "$bin" ] || [ ! -x "$bin/initdb" ]; then
		echo "skip  postgres live: set PG_BINDIR to the PostgreSQL server bin directory"
		exit 0
	fi
fi
if [ "$(id -u)" = 0 ]; then
	echo "skip  postgres live: initdb requires an unprivileged user"
	exit 0
fi

export LC_ALL=C
bounded 60 "$bin/initdb" -D "$data" -U postgres --no-locale -E UTF8 --no-sync \
	--auth-local=reject --auth-host=scram-sha-256 >"$tmp/init.log" 2>&1 ||
	{ cat "$tmp/init.log"; exit 1; }

# Only the unprivileged test role has a password. The server doesn't
# accept TCP connections until after single-user setup.
echo "CREATE ROLE reports LOGIN PASSWORD 'gyr-test';" >"$tmp/setup.sql"
bounded 30 "$bin/postgres" --single -D "$data" -c password_encryption=scram-sha-256 postgres \
	<"$tmp/setup.sql" >"$tmp/setup.log" 2>&1 || { cat "$tmp/setup.log"; exit 1; }

# Reuse the TLS suite's localhost fixture when the server supports TLS.
openssl=${OPENSSL:-openssl}
if command -v "$openssl" >/dev/null 2>&1 &&
	[ "$("$bin/postgres" -D "$data" -C ssl_library 2>/dev/null)" = OpenSSL ]; then
	cp "$root/test/tls/certs/p256.pem" "$data/server.crt" || exit 1
	"$openssl" pkey -inform DER -in "$root/test/tls/certs/p256.key.der" -out "$data/server.key" || exit 1
	chmod 600 "$data/server.key" || exit 1
	echo 'ssl = on' >>"$data/postgresql.conf"
fi

# PostgreSQL requires a nonzero port. Retry a different one if busy.
port=$((40000 + $$ % 10000))
attempt=1
while ! bounded 25 "$bin/pg_ctl" -D "$data" -w -t 20 -l "$tmp/server.log" \
	-o "-h 127.0.0.1 -p $port -c unix_socket_directories=" start; do
	if [ "$attempt" -ge 5 ] || ! grep -q 'Address already in use' "$tmp/server.log"; then
		cat "$tmp/server.log"
		exit 1
	fi
	port=$((port + 1))
	attempt=$((attempt + 1))
done
# The optional reuse run performs five round trips for each checkout.
limit=60
if [ -n "${GYR_POSTGRES_REUSE:-}" ]; then limit=600; fi
bounded "$limit" "$tmp/client" "$port" || { cat "$tmp/setup.log" "$tmp/server.log"; exit 1; }
if [ -f "$data/server.crt" ]; then
	bounded "$limit" "$tmp/client" "$port" "$data/server.crt" || { cat "$tmp/server.log"; exit 1; }
	echo "ok    postgres TLS upgrade and report"
fi
echo "ok    postgres live: $("$bin/postgres" --version)"
