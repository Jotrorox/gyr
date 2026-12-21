#!/bin/sh
# sh test/mysql/run.sh GYR ROOT. Only use a fresh, private data directory.
set -eu
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-mysql.XXXXXX")
pid=
cleanup() {
	if [ -n "$pid" ]; then
		kill "$pid" 2>/dev/null || :
		reap "$pid" 15 || :
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
bounded 180 "$gyr" build --locked "$root/lib/mysql/integration" -o "$tmp/client" || exit 1

bounded 180 "$gyr" build --locked "$root/lib/mysql/replica" -o "$tmp/replay" || exit 1
bin=${MYSQL_BINDIR:-}
if [ -z "$bin" ]; then
	if command -v mariadbd >/dev/null 2>&1; then
		bin=$(dirname "$(command -v mariadbd)")
	elif command -v mysqld >/dev/null 2>&1; then
		bin=$(dirname "$(command -v mysqld)")
	else
		echo "skip  mysql live: set MYSQL_BINDIR to the server binary directory"
		exit 0
	fi
fi
if [ "$(id -u)" = 0 ]; then
	echo "skip  mysql live: requires an unprivileged user"
	exit 0
fi
base=$(cd "$bin/.." && pwd)
data=$tmp/data
port=$((40000 + $$ % 10000))
mkdir "$data"
fail() {
	cat "$tmp/server.log" >&2
	exit 1
}
set -- --no-defaults --basedir="$base" --datadir="$data"
if [ -x "$bin/mariadbd" ]; then
	server=$bin/mariadbd
	installer=$bin/mariadb-install-db
	if [ ! -x "$installer" ]; then installer=$base/bin/mariadb-install-db; fi
	bounded 90 "$installer" "$@" --skip-test-db >"$tmp/server.log" 2>&1 || fail
else
	server=$bin/mysqld
	bounded 90 "$server" "$@" --initialize >"$tmp/server.log" 2>&1 || fail
	set -- "$@" --mysqlx=OFF --gtid-mode=ON --enforce-gtid-consistency=ON
fi
cat >"$tmp/setup.sql" <<'SQL'
CREATE DATABASE sales;
CREATE TABLE sales.origin(id INT UNSIGNED PRIMARY KEY, label VARCHAR(100), payload BLOB, score BIGINT, price DECIMAL(12,3), stamp DATETIME(6), elapsed TIME(3), moment TIMESTAMP(6) NULL, ratio FLOAT, bitmask BIT(10), tiny MEDIUMINT, code CHAR(4), doc JSON, shape GEOMETRY) ENGINE=InnoDB;
CREATE TABLE sales.mirror LIKE sales.origin;
CREATE USER 'reports'@'127.0.0.1' IDENTIFIED BY 'gyr-test';
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE, ALTER, DROP, INDEX, REFERENCES, CREATE VIEW, SHOW VIEW, CREATE ROUTINE, ALTER ROUTINE, EXECUTE, CREATE TEMPORARY TABLES ON sales.* TO 'reports'@'127.0.0.1';
GRANT REPLICATION SLAVE ON *.* TO 'reports'@'127.0.0.1';
SQL
tagged=0
if [ ! -x "$bin/mariadbd" ] && "$server" --no-defaults --version | grep -Eq 'Ver (8\.[4-9]|9\.|[1-9][0-9]+\.)'; then
	tagged=1
	echo "GRANT SESSION_VARIABLES_ADMIN, TRANSACTION_GTID_TAG ON *.* TO 'reports'@'127.0.0.1';" >>"$tmp/setup.sql"
fi
plugins=
if [ -x "$bin/mariadbd" ]; then
	for dir in "$base/lib/plugin" "$base/lib/mysql/plugin"; do
		if [ -f "$dir/auth_ed25519.so" ]; then
			set -- "$@" --plugin-dir="$dir"
			for plugin in ed25519 parsec; do
				[ -f "$dir/auth_$plugin.so" ] || continue
				set -- "$@" --plugin-load-add="auth_$plugin"
				echo "CREATE USER '$plugin'@'127.0.0.1' IDENTIFIED VIA $plugin USING PASSWORD('gyr-test');" >>"$tmp/setup.sql"
				plugins="$plugins $plugin"
			done
			break
		fi
	done
fi
# The packaged mysqld may only read files in its own temporary directory.
cert=$tmp/server.crt
cp "$root/test/tls/certs/p256.pem" "$cert"
bounded 15 "$tmp/client" --pem "$root/test/tls/certs/p256.key.der" "$tmp/server.key" || fail
set -- "$@" --ssl-cert="$cert" --ssl-key="$tmp/server.key"
"$server" "$@" --server-id=1 --binlog-format=ROW --binlog-row-image="${GYR_MYSQL_ROW_IMAGE:-MINIMAL}" --max-allowed-packet=64M --log-bin="$data/changes" --bind-address=127.0.0.1 --port="$port" --skip-name-resolve \
	--socket="$tmp/s" --pid-file="$tmp/pid" --init-file="$tmp/setup.sql" >"$tmp/server.log" 2>&1 &
pid=$!
i=0
while ! grep -qi 'ready for connections' "$tmp/server.log"; do
	kill -0 "$pid" 2>/dev/null && [ "$i" -lt 300 ] || fail
	sleep 0.1
	i=$((i + 1))
done
bounded 45 "$tmp/client" "$port" "$cert" || fail
echo "ok    mysql TLS upgrade and report"
# The TLS login also primes MySQL's caching_sha2_password fast path.
bounded 45 "$tmp/client" "$port" || fail
bounded 45 "$tmp/replay" "$port" "$tagged" || fail
for plugin in $plugins; do
	bounded 45 "$tmp/client" "$port" plugin "$plugin" || fail
	echo "ok    MariaDB $plugin"
done
echo "ok    mysql live: $("$server" --no-defaults --version)"
