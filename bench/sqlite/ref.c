/* The statements of src/main.gyr with the system's SQLite. */
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static sqlite3 *db;
static const char *only = "";

static uint64_t now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static uint64_t cpu(void)
{
	struct rusage r;
	getrusage(RUSAGE_SELF, &r);
	return (uint64_t)(r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000000000u +
	       (uint64_t)(r.ru_utime.tv_usec + r.ru_stime.tv_usec) * 1000u;
}

struct start { uint64_t wall, cpu; };

static struct start begin(void)
{
	return (struct start){now(), cpu()};
}

static void check(int rc)
{
	if (rc == SQLITE_OK || rc == SQLITE_DONE || rc == SQLITE_ROW) return;
	fprintf(stderr, "%s\n", sqlite3_errmsg(db));
	exit(1);
}

static int64_t next(uint64_t *seed, uint64_t n)
{
	*seed = *seed * 6364136223846793005u + 1442695040888963407u;
	return (int64_t)((*seed >> 33) % n);
}

static void label(int64_t id, char *out)
{
	snprintf(out, 64, "name-%llu-%lld", (unsigned long long)((uint64_t)id * 2654435761u % 4294967296u), (long long)id);
}

static void run(sqlite3_stmt *s)
{
	int rc;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {}
	check(rc);
	check(sqlite3_reset(s));
}

static void report(const char *what, struct start start, int64_t ops)
{
	uint64_t c = cpu() - start.cpu, w = now() - start.wall;
	printf("%s %llu %llu\n", what, (unsigned long long)(w / (uint64_t)ops), (unsigned long long)(c / (uint64_t)ops));
}

static void bind_row(sqlite3_stmt *s, int64_t id)
{
	char name[64];
	label(id, name);
	check(sqlite3_bind_int64(s, 1, id));
	check(sqlite3_bind_text(s, 2, name, -1, SQLITE_TRANSIENT));
	check(sqlite3_bind_zeroblob(s, 3, 100));
}

static void load(int64_t rows)
{
	sqlite3_stmt *s;
	check(sqlite3_prepare_v2(db, "SELECT count(*) FROM entries", -1, &s, 0));
	check(sqlite3_step(s));
	int64_t have = sqlite3_column_int64(s, 0);
	sqlite3_finalize(s);
	check(sqlite3_prepare_v2(db, "INSERT INTO entries VALUES(?,?,?)", -1, &s, 0));
	struct start start = begin();
	for (int64_t id = have; id < rows;) {
		check(sqlite3_exec(db, "BEGIN IMMEDIATE", 0, 0, 0));
		for (int i = 0; i < 1000 && id < rows; i++) {
			bind_row(s, ++id);
			run(s);
		}
		check(sqlite3_exec(db, "COMMIT", 0, 0, 0));
	}
	sqlite3_finalize(s);
	if (rows > have) report("load", start, rows - have);
}

static void measure(const char *what, const char *sql, int64_t rows, int64_t ops, int mode)
{
	sqlite3_stmt *s;
	char name[64];
	uint64_t seed = 42;
	if (*only && strcmp(only, what)) return;
	check(sqlite3_prepare_v2(db, sql, -1, &s, 0));
	struct start start = begin();
	for (int64_t i = 0; i < ops; i++) {
		int64_t id = next(&seed, (uint64_t)rows) + 1;
		if (mode == 0) check(sqlite3_bind_int64(s, 1, id));
		if (mode == 1) {
			label(id, name);
			check(sqlite3_bind_text(s, 1, name, -1, SQLITE_TRANSIENT));
		}
		if (mode == 2) bind_row(s, rows + i + 1);
		run(s);
	}
	report(what, start, ops);
	sqlite3_finalize(s);
}

int main(int argc, char **argv)
{
	if (argc != 4 && argc != 5) return 2;
	if (argc == 5) only = argv[4];
	int64_t rows = atoll(argv[2]), ops = atoll(argv[3]);
	if (rows <= 0 || ops <= 0) return 2;
	check(sqlite3_open(argv[1], &db));
	/* The cache size of lib/sqlite. */
	check(sqlite3_exec(db, "PRAGMA cache_size=-8192; PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; CREATE TABLE IF NOT EXISTS entries(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE, value BLOB NOT NULL) STRICT", 0, 0, 0));
	load(rows);
	measure("select_rowid", "SELECT value FROM entries WHERE id=?", rows, ops, 0);
	measure("select_unique", "SELECT id FROM entries WHERE name=?", rows, ops, 1);
	measure("range_50", "SELECT id, value FROM entries WHERE id>=? ORDER BY id LIMIT 50", rows, ops, 0);
	measure("update", "UPDATE entries SET value=zeroblob(101) WHERE id=?", rows, ops, 0);
	measure("insert", "INSERT INTO entries VALUES(?,?,?)", rows, ops, 2);
	measure("upsert", "INSERT INTO entries VALUES(?,?,?) ON CONFLICT(id) DO UPDATE SET value=excluded.value", rows, ops, 2);
	measure("delete", "DELETE FROM entries WHERE id=? AND name=? AND length(value)=length(?)", rows, ops, 2);
	check(sqlite3_exec(db, "PRAGMA synchronous=FULL", 0, 0, 0));
	measure("insert_full", "INSERT INTO entries VALUES(?,?,?)", rows, ops / 4 + 1, 2);
	measure("delete_full", "DELETE FROM entries WHERE id=? AND name=? AND length(value)=length(?)", rows, ops / 4 + 1, 2);
	sqlite3_close(db);
	return 0;
}
