/* Unit tests for the content-addressed IR cache (src/cache.h, src/cache.c):
 *  - Deterministic cache keys & import-order independence
 *  - Sensitivity to source, imports, target, mote.lock, compiler tag, root pattern
 *  - Hit/miss lifecycle, structured module IR+summary+root_spec blob round-trip
 *  - Caller root-pattern isolation (changing caller A keeps caller B a hit)
 *  - Atomic write (no leftover .tmp files, clean overwrite)
 *  - Cache poisoning detection (1-bit payload flip, magic/version corruption,
 *    header/payload truncation, trailing garbage, cross-key file swap) + recovery
 *  - 100-module incremental rebuild simulation (cold, warm, leaf edit,
 *    implementation-only edit, interface-breaking edit) */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "cache.h"
#include "check.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void rm_rf(const char *path)
{
	struct stat st;
	if (lstat(path, &st) != 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		DIR *d = opendir(path);
		if (d) {
			struct dirent *e;
			while ((e = readdir(d)) != NULL) {
				if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
					continue;
				char child[4096];
				int n = snprintf(child, sizeof child, "%s/%s", path, e->d_name);
				if (n > 0 && (size_t)n < sizeof child)
					rm_rf(child);
			}
			closedir(d);
		}
		rmdir(path);
	} else {
		unlink(path);
	}
}

static int make_temp_root(char buf[256])
{
	const char *tmp = getenv("TMPDIR");
	if (!tmp || !*tmp)
		tmp = "/tmp";
	size_t len = strlen(tmp);
	while (len > 1 && tmp[len - 1] == '/')
		len--;
	snprintf(buf, 256, "%.*s/mote-cache-test.XXXXXX", (int)len, tmp);
	return mkdtemp(buf) != NULL ? 0 : -1;
}

static void digest_str(const char *s, uint8_t out[SHA256_LEN])
{
	sha256(s, strlen(s), out);
}

static void test_key_determinism_and_sensitivity(void)
{
	uint8_t target[SHA256_LEN], target2[SHA256_LEN];
	uint8_t lock[SHA256_LEN], zero_lock[SHA256_LEN];
	uint8_t root_a[SHA256_LEN], root_b[SHA256_LEN];
	digest_str("target:linux-aarch64-v1", target);
	digest_str("target:linux-x86_64-v1", target2);
	digest_str("lock:v1", lock);
	memset(zero_lock, 0, sizeof zero_lock);
	cache_root_pattern_digest("parse_hdr", 0x3u, "ram", 3, root_a);
	cache_root_pattern_digest("parse_hdr", 0x1u, "ram", 3, root_b);

	struct cache_import_digest imps_ab[2];
	imps_ab[0].name = "std.net";
	digest_str("iface:std.net:v1", imps_ab[0].digest);
	imps_ab[1].name = "std.http";
	digest_str("iface:std.http:v1", imps_ab[1].digest);

	struct cache_import_digest imps_ba[2] = {imps_ab[1], imps_ab[0]};

	const char *src = "pub fn add(a: i64, b: i64) -> i64 { a + b }\n";
	struct cache_key_input in1 = {
		.source = (const uint8_t *)src,
		.source_len = strlen(src),
		.imports = imps_ab,
		.nimports = 2,
		.target_digest = target,
		.lock_digest = lock,
		.root_digest = root_a,
		.compiler_tag = "mote-0.4",
	};
	struct cache_key_input in2 = in1;
	in2.imports = imps_ba; /* reversed order */

	uint8_t k1[SHA256_LEN], k2[SHA256_LEN], k3[SHA256_LEN];
	cache_key_compute(&in1, k1);
	cache_key_compute(&in2, k2);
	CHECK(memcmp(k1, k2, SHA256_LEN) == 0);

	/* Changing source changes key. */
	struct cache_key_input mod = in1;
	const char *src2 = "pub fn add(a: i64, b: i64) -> i64 { a +% b }\n";
	mod.source = (const uint8_t *)src2;
	mod.source_len = strlen(src2);
	cache_key_compute(&mod, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);

	/* Changing target changes key. */
	mod = in1;
	mod.target_digest = target2;
	cache_key_compute(&mod, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);

	/* Absent lock != present lock != all-zero lock. */
	mod = in1;
	mod.lock_digest = NULL;
	uint8_t k_nolock[SHA256_LEN], k_zlock[SHA256_LEN];
	cache_key_compute(&mod, k_nolock);
	mod.lock_digest = zero_lock;
	cache_key_compute(&mod, k_zlock);
	CHECK(memcmp(k1, k_nolock, SHA256_LEN) != 0);
	CHECK(memcmp(k_nolock, k_zlock, SHA256_LEN) != 0);

	/* Changing caller root pattern changes key. */
	mod = in1;
	mod.root_digest = root_b;
	cache_key_compute(&mod, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);

	/* Changing compiler ABI tag changes key. */
	mod = in1;
	mod.compiler_tag = "mote-0.5";
	cache_key_compute(&mod, k3);
	CHECK(memcmp(k1, k3, SHA256_LEN) != 0);
}

static void test_hit_miss_and_blob(const char *root)
{
	struct ir_cache c;
	CHECK(cache_open(&c, root) == 0);

	/* Verify <project_root>/.mote/cache directory was created. */
	char expected_dir[512];
	snprintf(expected_dir, sizeof expected_dir, "%s/.mote/cache", root);
	struct stat st;
	CHECK(stat(expected_dir, &st) == 0 && S_ISDIR(st.st_mode));

	arena a = {0};
	const char *src = "pub fn fib(n: u64) -> u64 { n }\n";
	uint8_t target[SHA256_LEN];
	digest_str("macos-arm64", target);
	struct cache_key_input kin = {
		.source = (const uint8_t *)src,
		.source_len = strlen(src),
		.target_digest = target,
	};
	uint8_t key[SHA256_LEN];
	cache_key_compute(&kin, key);

	struct cache_entry got;
	CHECK(cache_get(&c, &a, key, &got) == CACHE_MISS);
	CHECK(c.stats.misses == 1);
	CHECK(c.stats.hits == 0);

	/* Encode structured module blob (IR + summary + root_spec). */
	struct cache_module_blob blob;
	digest_str("pub fn fib(u64)->u64", blob.interface_digest);
	const char *ir_txt = "fn fib(r0: u64) -> u64 { b0: ret r0 }";
	const char *sum_txt = "summary:fib:pure:stack=16";
	const char *spec_txt = "spec:default";
	blob.ir_bytes = (const uint8_t *)ir_txt;
	blob.ir_len = (uint32_t)strlen(ir_txt);
	blob.summary_bytes = (const uint8_t *)sum_txt;
	blob.summary_len = (uint32_t)strlen(sum_txt);
	blob.root_spec_bytes = (const uint8_t *)spec_txt;
	blob.root_spec_len = (uint32_t)strlen(spec_txt);

	size_t plen = 0;
	uint8_t *packed = cache_blob_encode(&a, &blob, &plen);
	CHECK(packed != NULL && plen > 0);

	struct cache_entry put = {
		.kind = CACHE_KIND_MODULE_IR,
		.payload_len = plen,
		.payload = packed,
	};
	memcpy(put.key, key, SHA256_LEN);
	CHECK(cache_put(&c, &put) == 0);
	CHECK(c.stats.writes == 1);
	CHECK(c.stats.bytes_written == MOTE_CACHE_HEADER_LEN + plen);

	CHECK(cache_get(&c, &a, key, &got) == CACHE_HIT);
	CHECK(c.stats.hits == 1);
	CHECK(got.version == MOTE_CACHE_VERSION);
	CHECK(got.kind == CACHE_KIND_MODULE_IR);
	CHECK(got.payload_len == plen);
	CHECK(memcmp(got.payload, packed, plen) == 0);
	CHECK(c.stats.bytes_read == MOTE_CACHE_HEADER_LEN + plen);

	struct cache_module_blob decoded;
	CHECK(cache_blob_decode(got.payload, (size_t)got.payload_len, &decoded) == 0);
	CHECK(memcmp(decoded.interface_digest, blob.interface_digest, SHA256_LEN) == 0);
	CHECK(decoded.ir_len == blob.ir_len);
	CHECK(memcmp(decoded.ir_bytes, blob.ir_bytes, blob.ir_len) == 0);
	CHECK(decoded.summary_len == blob.summary_len);
	CHECK(memcmp(decoded.summary_bytes, blob.summary_bytes, blob.summary_len) == 0);
	CHECK(decoded.root_spec_len == blob.root_spec_len);
	CHECK(memcmp(decoded.root_spec_bytes, blob.root_spec_bytes, blob.root_spec_len) == 0);

	arena_free(&a);
}

static void test_caller_root_pattern_isolation(const char *root)
{
	struct ir_cache c;
	CHECK(cache_open(&c, root) == 0);
	arena a = {0};

	const char *callee_src = "pub fn copy_buf(dst: &mut [u8], src: &[u8]) { /* ... */ }\n";
	uint8_t target[SHA256_LEN];
	digest_str("linux-aarch64", target);

	/* Caller A passes (ram, flash); Caller B passes (ram, ram). */
	uint8_t pat_a1[SHA256_LEN], pat_a2[SHA256_LEN], pat_b[SHA256_LEN];
	cache_root_pattern_digest("copy_buf", 0x01u, "callerA:ram,flash", 17, pat_a1);
	cache_root_pattern_digest("copy_buf", 0x02u, "callerA:ram,mapped", 18, pat_a2);
	cache_root_pattern_digest("copy_buf", 0x03u, "callerB:ram,ram", 15, pat_b);

	struct cache_key_input base = {
		.source = (const uint8_t *)callee_src,
		.source_len = strlen(callee_src),
		.target_digest = target,
	};

	uint8_t key_a1[SHA256_LEN], key_a2[SHA256_LEN], key_b[SHA256_LEN];
	base.root_digest = pat_a1;
	cache_key_compute(&base, key_a1);
	base.root_digest = pat_b;
	cache_key_compute(&base, key_b);
	base.root_digest = pat_a2;
	cache_key_compute(&base, key_a2);

	const char *ir_a1 = "ir:copy_buf:ram_flash";
	const char *ir_b = "ir:copy_buf:ram_ram";
	const char *ir_a2 = "ir:copy_buf:ram_mapped";

	struct cache_entry ea1 = {.kind = CACHE_KIND_ROOT_SPEC,
				  .payload = (const uint8_t *)ir_a1,
				  .payload_len = strlen(ir_a1)};
	memcpy(ea1.key, key_a1, SHA256_LEN);
	struct cache_entry eb = {.kind = CACHE_KIND_ROOT_SPEC,
				 .payload = (const uint8_t *)ir_b,
				 .payload_len = strlen(ir_b)};
	memcpy(eb.key, key_b, SHA256_LEN);

	CHECK(cache_put(&c, &ea1) == 0);
	CHECK(cache_put(&c, &eb) == 0);

	/* Now caller A changes its call site root pattern from pat_a1 -> pat_a2.
	 * Caller A's new specialisation must miss, while Caller B stays a cache hit! */
	struct cache_entry got;
	CHECK(cache_get(&c, &a, key_a2, &got) == CACHE_MISS);
	CHECK(cache_get(&c, &a, key_b, &got) == CACHE_HIT);
	CHECK(got.payload_len == strlen(ir_b));
	CHECK(memcmp(got.payload, ir_b, got.payload_len) == 0);

	/* Store caller A's new specialisation and confirm both hit cleanly. */
	struct cache_entry ea2 = {.kind = CACHE_KIND_ROOT_SPEC,
				  .payload = (const uint8_t *)ir_a2,
				  .payload_len = strlen(ir_a2)};
	memcpy(ea2.key, key_a2, SHA256_LEN);
	CHECK(cache_put(&c, &ea2) == 0);

	CHECK(cache_get(&c, &a, key_a2, &got) == CACHE_HIT);
	CHECK(memcmp(got.payload, ir_a2, got.payload_len) == 0);
	CHECK(cache_get(&c, &a, key_b, &got) == CACHE_HIT);
	CHECK(memcmp(got.payload, ir_b, got.payload_len) == 0);

	arena_free(&a);
}

static void flip_byte_at(const char *path, long offset, uint8_t mask)
{
	FILE *fp = fopen(path, "r+b");
	CHECK(fp != NULL);
	if (!fp)
		return;
	CHECK(fseek(fp, offset, SEEK_SET) == 0);
	int ch = fgetc(fp);
	CHECK(ch != EOF);
	CHECK(fseek(fp, offset, SEEK_SET) == 0);
	CHECK(fputc((ch ^ mask) & 0xff, fp) != EOF);
	CHECK(fclose(fp) == 0);
}

static void test_atomic_write_and_poisoning(const char *root)
{
	struct ir_cache c;
	CHECK(cache_open(&c, root) == 0);
	arena a = {0};

	uint8_t key[SHA256_LEN], other_key[SHA256_LEN];
	digest_str("module:poison_target", key);
	digest_str("module:other_valid", other_key);

	const char *payload1 = "IR-PAYLOAD-V1-0123456789abcdef";
	const char *payload2 = "IR-PAYLOAD-V2-atomic-replacement-complete";

	struct cache_entry e = {.kind = CACHE_KIND_MODULE_IR,
				.payload = (const uint8_t *)payload1,
				.payload_len = strlen(payload1)};
	memcpy(e.key, key, SHA256_LEN);
	CHECK(cache_put(&c, &e) == 0);

	/* Atomic overwrite with payload2. */
	e.payload = (const uint8_t *)payload2;
	e.payload_len = strlen(payload2);
	CHECK(cache_put(&c, &e) == 0);

	/* Verify no leftover .tmp.* files exist in the fan-out directory. */
	char hex[65];
	cache_key_hex(key, hex);
	char sub[MOTE_CACHE_PATH_MAX];
	CHECK(snprintf(sub, sizeof sub, "%s/%c%c", c.dir, hex[0], hex[1]) < (int)sizeof sub);
	DIR *d = opendir(sub);
	CHECK(d != NULL);
	if (d) {
		struct dirent *de;
		while ((de = readdir(d)) != NULL)
			CHECK(strncmp(de->d_name, ".tmp.", 5) != 0);
		closedir(d);
	}

	struct cache_entry got;
	CHECK(cache_get(&c, &a, key, &got) == CACHE_HIT);
	CHECK(got.payload_len == strlen(payload2));
	CHECK(memcmp(got.payload, payload2, got.payload_len) == 0);

	char path[MOTE_CACHE_PATH_MAX];
	CHECK(cache_entry_path(&c, key, path, sizeof path) == 0);

	/* Case 1: 1-bit flip in payload -> CACHE_POISONED! */
	flip_byte_at(path, (long)MOTE_CACHE_HEADER_LEN + 5, 0x01u);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 1);
	CHECK(strstr(cache_last_error(&c), "poisoned") != NULL);

	/* Restore clean entry and verify recovery. */
	CHECK(cache_put(&c, &e) == 0);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_HIT);

	/* Case 2: 1-bit flip in embedded SHA-256 digest -> CACHE_POISONED! */
	flip_byte_at(path, 60, 0x80u);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 2);

	/* Case 3: Corrupt magic byte -> CACHE_POISONED! */
	CHECK(cache_put(&c, &e) == 0);
	flip_byte_at(path, 0, 0x01u);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 3);

	/* Case 4: Corrupt version -> CACHE_POISONED! */
	CHECK(cache_put(&c, &e) == 0);
	flip_byte_at(path, 4, 0x02u);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 4);

	/* Case 5: Truncate payload by 1 byte -> CACHE_POISONED! */
	CHECK(cache_put(&c, &e) == 0);
	CHECK(truncate(path, (off_t)(MOTE_CACHE_HEADER_LEN + strlen(payload2) - 1)) == 0);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 5);

	/* Case 6: Truncate header -> CACHE_POISONED! */
	CHECK(truncate(path, 16) == 0);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 6);

	/* Case 7: Append 1 extra trailing byte -> CACHE_POISONED! */
	CHECK(cache_put(&c, &e) == 0);
	FILE *fp = fopen(path, "ab");
	CHECK(fp != NULL);
	if (fp) {
		CHECK(fputc(0x42, fp) != EOF);
		CHECK(fclose(fp) == 0);
	}
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 7);

	/* Case 8: Valid cache file copied onto another key's path (swap attack) -> CACHE_POISONED! */
	struct cache_entry e_other = {.kind = CACHE_KIND_MODULE_IR,
				      .payload = (const uint8_t *)payload1,
				      .payload_len = strlen(payload1)};
	memcpy(e_other.key, other_key, SHA256_LEN);
	CHECK(cache_put(&c, &e_other) == 0);

	char other_path[MOTE_CACHE_PATH_MAX];
	CHECK(cache_entry_path(&c, other_key, other_path, sizeof other_path) == 0);
	FILE *src_f = fopen(other_path, "rb");
	FILE *dst_f = fopen(path, "wb");
	CHECK(src_f != NULL && dst_f != NULL);
	if (src_f && dst_f) {
		uint8_t tmp[512];
		size_t nr;
		while ((nr = fread(tmp, 1, sizeof tmp, src_f)) > 0)
			CHECK(fwrite(tmp, 1, nr, dst_f) == nr);
	}
	if (src_f)
		fclose(src_f);
	if (dst_f)
		fclose(dst_f);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_POISONED);
	CHECK(c.stats.poisoned == 8);
	CHECK(strstr(cache_last_error(&c), "key") != NULL);

	/* Final clean recomputation restores hit. */
	CHECK(cache_put(&c, &e) == 0);
	CHECK(cache_get(&c, &a, key, &got) == CACHE_HIT);

	arena_free(&a);
}

struct sim_module {
	char name[32];
	char src[128];
	uint8_t iface_digest[SHA256_LEN];
};

static void run_100_build(struct ir_cache *c, arena *a, const struct sim_module mods[100],
			  const uint8_t target[SHA256_LEN], const uint8_t lock[SHA256_LEN],
			  uint32_t *out_hits, uint32_t *out_misses)
{
	uint32_t hits = 0, misses = 0;
	for (uint32_t i = 0; i < 100; i++) {
		struct cache_import_digest imps[2];
		uint32_t nimp = 0;
		if (i > 0) {
			imps[nimp].name = mods[i - 1].name;
			memcpy(imps[nimp].digest, mods[i - 1].iface_digest, SHA256_LEN);
			nimp++;
		}
		if (i >= 2 && (i / 2) != (i - 1)) {
			imps[nimp].name = mods[i / 2].name;
			memcpy(imps[nimp].digest, mods[i / 2].iface_digest, SHA256_LEN);
			nimp++;
		}
		struct cache_key_input kin = {
			.source = (const uint8_t *)mods[i].src,
			.source_len = strlen(mods[i].src),
			.imports = imps,
			.nimports = nimp,
			.target_digest = target,
			.lock_digest = lock,
			.compiler_tag = "mote-phase4",
		};
		uint8_t key[SHA256_LEN];
		cache_key_compute(&kin, key);

		struct cache_entry got;
		enum cache_status st = cache_get(c, a, key, &got);
		if (st == CACHE_HIT) {
			hits++;
		} else {
			CHECK(st == CACHE_MISS);
			misses++;
			char ir_buf[128];
			int n = snprintf(ir_buf, sizeof ir_buf, "IR(%s):%s", mods[i].name,
					 mods[i].src);
			struct cache_entry put = {.kind = CACHE_KIND_MODULE_IR,
						  .payload = (const uint8_t *)ir_buf,
						  .payload_len = (uint64_t)n};
			memcpy(put.key, key, SHA256_LEN);
			CHECK(cache_put(c, &put) == 0);
		}
	}
	*out_hits = hits;
	*out_misses = misses;
}

static void test_100_module_incremental_rebuild(const char *root)
{
	struct ir_cache c;
	CHECK(cache_open(&c, root) == 0);
	arena a = {0};

	struct sim_module mods[100];
	for (uint32_t i = 0; i < 100; i++) {
		snprintf(mods[i].name, sizeof mods[i].name, "mod_%03u", i);
		snprintf(mods[i].src, sizeof mods[i].src,
			 "pub fn f_%03u(x: u64) -> u64 { x +%% %u }\n", i, i);
		char sig[64];
		snprintf(sig, sizeof sig, "pub fn f_%03u(u64)->u64:v1", i);
		digest_str(sig, mods[i].iface_digest);
	}
	uint8_t target[SHA256_LEN], lock[SHA256_LEN];
	digest_str("linux-x86_64", target);
	digest_str("mote.lock:v1", lock);

	uint32_t hits = 0, misses = 0;

	/* 1. Cold build: 0 hits, 100 misses. */
	run_100_build(&c, &a, mods, target, lock, &hits, &misses);
	CHECK(hits == 0 && misses == 100);
	CHECK(c.stats.writes == 100);

	/* 2. Warm rebuild (no edits): 100 hits, 0 misses. */
	arena_reset(&a);
	run_100_build(&c, &a, mods, target, lock, &hits, &misses);
	CHECK(hits == 100 && misses == 0);
	CHECK(c.stats.writes == 100);

	/* 3. Implementation-only edit in mid-graph mod_050 (interface unchanged):
	 *    ONLY mod_050 recompiles; all 99 other modules hit cache! */
	snprintf(mods[50].src, sizeof mods[50].src,
		 "pub fn f_050(x: u64) -> u64 { (x +%% 25) +%% 25 }\n");
	arena_reset(&a);
	run_100_build(&c, &a, mods, target, lock, &hits, &misses);
	CHECK(hits == 99 && misses == 1);
	CHECK(c.stats.writes == 101);

	/* 4. Public interface change in mod_095: mod_095 + direct/transitive
	 *    dependents mod_096, mod_097, mod_098, mod_099? Wait: imports use
	 *    each direct dependency's interface digest, so mod_095 (source changed)
	 *    and mod_096 (imports mod_095's interface digest) miss, while mod_097..099
	 *    whose own direct import mod_096 kept the same interface digest HIT! */
	snprintf(mods[95].src, sizeof mods[95].src,
		 "pub fn f_095(x: u64, y: u64) -> u64 { x +%% y }\n");
	digest_str("pub fn f_095(u64,u64)->u64:v2", mods[95].iface_digest);
	arena_reset(&a);
	run_100_build(&c, &a, mods, target, lock, &hits, &misses);
	CHECK(hits == 98 && misses == 2);
	CHECK(c.stats.writes == 103);

	/* 5. Second warm rebuild after edit: back to 100 hits! */
	arena_reset(&a);
	run_100_build(&c, &a, mods, target, lock, &hits, &misses);
	CHECK(hits == 100 && misses == 0);
	CHECK(c.stats.poisoned == 0);

	arena_free(&a);
}

int main(void)
{
	test_key_determinism_and_sensitivity();

	char r1[256], r2[256], r3[256], r4[256];
	CHECK(make_temp_root(r1) == 0);
	CHECK(make_temp_root(r2) == 0);
	CHECK(make_temp_root(r3) == 0);
	CHECK(make_temp_root(r4) == 0);

	test_hit_miss_and_blob(r1);
	test_caller_root_pattern_isolation(r2);
	test_atomic_write_and_poisoning(r3);
	test_100_module_incremental_rebuild(r4);

	rm_rf(r1);
	rm_rf(r2);
	rm_rf(r3);
	rm_rf(r4);

	return CHECK_DONE();
}
