/* The commands of an ESP part until the RV32 backend and the manifests
 * exist (docs/esp.md §3, §5, §7, §9): gyr build X.espimg, and gyr flash
 * for a project whose gyr.toml says programmer = "esp", for an
 * application image, and for OFFSET=FILE pairs. */

#include "arena.h"
#include "blobs.h"
#include "diag.h"
#include "driver.h"
#include "flash.h"
#include "esp_secure.h"
#include "flash_esp.h"
#include "md5.h"
#include "path.h"
#include "sha256.h"
#include "thumb.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define ESP_PATH_MAX 2048
#define ESPIMG_LINE_MAX 4096      /* bytes of a description's line */
#define ESPIMG_FILE_MAX 0x1000000 /* bytes of a file gyr reads here */

static int ends_with(const char *s, const char *suffix)
{
	size_t n = strlen(s), m = strlen(suffix);
	return n >= m && !strcmp(s + n - m, suffix);
}

static const char *base_name(const char *path)
{
	const char *b = strrchr(path, '/');
	return b ? b + 1 : path;
}

/* The directory of path as a prefix: "" or "dir/". */
static void dir_prefix(const char *path, char *buf, size_t n)
{
	const char *b = strrchr(path, '/');
	snprintf(buf, n, "%.*s", b ? (int)(b - path + 1) : 0, path);
}

static uint8_t *read_file(arena *a, const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	long sz = -1;
	if (f && fseek(f, 0, SEEK_END) == 0)
		sz = ftell(f);
	if (!f || sz < 0 || sz > ESPIMG_FILE_MAX || fseek(f, 0, SEEK_SET) != 0) {
		error_plain("cannot read '%s': %s", path, !f || sz < 0 ? strerror(errno)
			    : "more than ESPIMG_FILE_MAX = 16 MiB");
		if (f)
			fclose(f);
		return NULL;
	}
	uint8_t *b = arena_alloc(a, (size_t)sz + 1);
	*len = fread(b, 1, (size_t)sz, f);
	fclose(f);
	return b;
}

static int parse_u32(const char *s, uint32_t *out)
{
	char *end;
	errno = 0;
	unsigned long long v = strtoull(s, &end, 0);
	if (end == s || *end || errno || v > UINT32_MAX || s[0] == '-')
		return -1;
	*out = (uint32_t)v;
	return 0;
}

static void hex_of(char *out, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		snprintf(out + 2 * i, 3, "%02x", b[i]);
}

/* ---- --secure: the key and the signing (docs/esp.md §13.4-§13.6) -------------------- */

struct signer {
	int on;                       /* --secure */
	struct esp_sign_key k;
	uint8_t salt[RSA_PSS_SALT];
	int fixed_salt;               /* --salt: the same for every block */
};

/* The key of --key, else toml_key ([secure] key, relative to prefix, or
 * beginning with ~/), and the salt. An exit code. */
static int signer_open(const struct opts *o, const char *toml_key, const char *prefix,
		       struct signer *sg)
{
	char path[2 * ESP_PATH_MAX], err[2 * ESP_PATH_MAX + RSA_ERR], h[2 * SHA256_LEN + 1];
	const char *home = getenv("HOME");
	memset(sg, 0, sizeof *sg);
	if (!o->secure) {
		if (o->key || o->salt) {
			error_plain("%s signs nothing without --secure: --key and --salt go with it "
				    "(docs/targets.md)", o->cmd == CMD_BUILD ? "build" : "flash");
			return EXIT_USAGE;
		}
		if (toml_key && toml_key[0])
			printf("esp: [secure] key is set and --secure was not given: the images are not "
			       "signed\n");
		return EXIT_OK;
	}
	if (o->key) {
		snprintf(path, sizeof path, "%s", o->key);
	} else if (toml_key && toml_key[0]) {
		if (!strncmp(toml_key, "~/", 2) && home)
			snprintf(path, sizeof path, "%s/%s", home, toml_key + 2);
		else
			snprintf(path, sizeof path, "%s%s", path_is_abs(toml_key) ? "" : prefix, toml_key);
	} else {
		error_plain("--secure: no key: give --key KEY.pem%s", prefix ? ", or [secure] key = "
			    "\"PATH\" in gyr.toml" : "");
		return EXIT_USAGE;
	}
	if (o->salt) {
		size_t n = strlen(o->salt);
		int bad = n != 2 * RSA_PSS_SALT;
		for (size_t i = 0; i < n && !bad; i++) {
			char d[2] = {o->salt[i], 0};
			if (!isxdigit((unsigned char)d[0]))
				bad = 1;
			else
				sg->salt[i / 2] = (uint8_t)(sg->salt[i / 2] << 4 | strtoul(d, NULL, 16));
		}
		if (bad) {
			error_plain("--salt takes %d bytes as %d hex digits, not '%s'", RSA_PSS_SALT,
				    2 * RSA_PSS_SALT, o->salt);
			return EXIT_USAGE;
		}
		sg->fixed_salt = 1;
	}
	if (esp_secure_load_key(path, &sg->k, err, sizeof err) != 0) {
		error_plain("--secure: %s", err);
		return EXIT_ERRORS;
	}
	sg->on = 1;
	hex_of(h, sg->k.digest, SHA256_LEN);
	printf("esp: signing key %s: RSA-%d%s, key digest %s\n", o->key ? o->key : toml_key,
	       RSA_SB2_BITS, sg->k.has_private ? "" : " (public half)", h);
	fflush(stdout);
	return EXIT_OK;
}

/* The image *b (*n bytes, called name) as --secure flashes or writes it:
 * signed in a, or with append its next block; one that is signed already
 * is kept when a block of the key verifies. note says which. 0, or 1
 * after reporting. */
static int signer_apply(arena *a, struct signer *sg, const char *name, const uint8_t **b,
			size_t *n, int append, char *note, size_t notelen)
{
	static struct esp_sector sec;
	char err[RSA_ERR + 200];
	uint32_t len = 0;
	int at = 0;
	if (esp_secure_read(*b, *n, &sec) && !append) {
		int mine = 0;
		for (int i = 0; i < sec.n; i++)
			mine |= sec.blk[i].ok && !memcmp(sec.blk[i].key, sg->k.digest, SHA256_LEN);
		if (!esp_secure_ok(&sec)) {
			esp_secure_print(&sec, stdout);
			error_plain("--secure: %s is signed, and its signature does not verify", name);
			return 1;
		}
		if (!mine) {
			error_plain("--secure: %s is signed, but none of its %d block%s is this key's "
				    "(gyr build --secure adds a block)", name, sec.n, sec.n == 1 ? "" : "s");
			return 1;
		}
		snprintf(note, notelen, "signed already");
		return 0;
	}
	if (!sg->k.has_private) {
		error_plain("--secure: signing %s takes the private key, and the key given is a "
			    "public one", name);
		return 1;
	}
	if (!sg->fixed_salt && rsa_random(sg->salt, sizeof sg->salt) != 0) {
		error_plain("--secure: cannot read a salt from /dev/urandom");
		return 1;
	}
	uint8_t *out = esp_secure_sign(a, *b, *n, &sg->k.key, sg->salt, &len, &at, err, sizeof err);
	if (!out) {
		error_plain("--secure: %s: %s", name, err);
		return 1;
	}
	*b = out;
	*n = len;
	snprintf(note, notelen, at ? "signed: block %d added" : "signed", at);
	return 0;
}

/* ---- an image description (docs/esp.md §3) ----------------------------------------- */

static int espimg_parse(arena *a, const char *path, struct esp_image_spec *s, int *has_flash)
{
	char line[ESPIMG_LINE_MAX], prefix[ESP_PATH_MAX];
	FILE *f = fopen(path, "r");
	int errors = 0, lineno = 0, has_entry = 0;
	if (!f) {
		error_plain("cannot read '%s': %s", path, strerror(errno));
		return 1;
	}
	dir_prefix(path, prefix, sizeof prefix);
	memset(s, 0, sizeof *s);
	s->flash = (struct esp_flash_cfg)ESP_FLASH_DEFAULT;
	s->max_rev = ESP_REV_ANY;
	*has_flash = 0;
#define BAD(...) \
	do { \
		char m_[400]; \
		snprintf(m_, sizeof m_, __VA_ARGS__); \
		error_plain("%s:%d: %s", path, lineno, m_); \
		errors++; \
	} while (0)
	while (fgets(line, sizeof line, f) && errors < 8) {
		char *tok[ESPIMG_LINE_MAX / 2 + 1];
		int n = 0;
		lineno++;
		line[strcspn(line, "#\r\n")] = 0;
		for (char *t = strtok(line, " \t"); t; t = strtok(NULL, " \t"))
			tok[n++] = t;
		if (!n)
			continue;
		if (!strcmp(tok[0], "chip")) {
			if (n != 2 || !(s->chip = esp_chip_by_name(tok[1])))
				BAD("chip takes esp32c3 or esp32c6%s%s", n == 2 ? ", not " : "", n == 2 ? tok[1] : "");
		} else if (!strcmp(tok[0], "entry")) {
			if (n != 2 || parse_u32(tok[1], &s->entry) != 0)
				BAD("entry takes an address, as in entry 0x42000020");
			has_entry = 1;
		} else if (!strcmp(tok[0], "flash")) {
			if (n != 4 || esp_parse_mode(tok[1], &s->flash.mode) != 0 ||
			    esp_parse_freq(tok[2], &s->flash.freq) != 0 ||
			    esp_parse_size(tok[3], &s->flash.size) != 0)
				BAD("flash takes a mode (qio, qout, dio, dout), a frequency (80m, 40m, 26m, 20m) "
				    "and a size (1MB, 2MB, 4MB, 8MB, 16MB), as in flash dio 80m 4MB");
			*has_flash = 1;
		} else if (!strcmp(tok[0], "revisions")) {
			uint32_t lo = 0, hi = ESP_REV_ANY;
			if (n != 3 || parse_u32(tok[1], &lo) != 0 || lo >= ESP_REV_ANY ||
			    (strcmp(tok[2], "any") && (parse_u32(tok[2], &hi) != 0 || hi >= ESP_REV_ANY)))
				BAD("revisions takes the minimal and the maximal chip revision, major x 100 + "
				    "minor, the second may be any: as in revisions 3 any");
			s->min_rev = (uint16_t)lo;
			s->max_rev = (uint16_t)hi;
		} else if (!strcmp(tok[0], "segment")) {
			struct esp_segment g = {0};
			if (s->nseg == ESP_IMAGE_MAX_SEGMENTS) {
				BAD("more than ESP_IMAGE_MAX_SEGMENTS = %d segments", ESP_IMAGE_MAX_SEGMENTS);
				break;
			}
			if (n < 4 || parse_u32(tok[1], &g.addr) != 0) {
				BAD("a segment is 'segment ADDR hex BYTES...', 'segment ADDR fill COUNT BYTE' or "
				    "'segment ADDR file NAME'");
			} else if (!strcmp(tok[2], "hex")) {
				uint8_t *d = arena_alloc(a, (size_t)n);
				for (int k = 3; k < n; k++) {
					uint32_t v;
					char h[40];
					snprintf(h, sizeof h, "0x%.30s", tok[k]);
					if (strlen(tok[k]) != 2 || parse_u32(h, &v) != 0) {
						BAD("'%s' is not a byte in hex (two digits)", tok[k]);
						break;
					}
					d[k - 3] = (uint8_t)v;
				}
				g.data = d;
				g.len = (uint32_t)(n - 3);
			} else if (!strcmp(tok[2], "fill")) {
				uint32_t count = 0, v = 0;
				if (n != 5 || parse_u32(tok[3], &count) != 0 || !count || count >= ESP_SEG_MAX ||
				    parse_u32(tok[4], &v) != 0 || v > 0xFF) {
					BAD("fill takes a count and a byte, as in fill 64 0xa5");
				} else {
					uint8_t *d = arena_alloc(a, count);
					memset(d, (int)v, count);
					g.data = d;
					g.len = count;
				}
			} else if (!strcmp(tok[2], "file") && n == 4) {
				char p[2 * ESP_PATH_MAX];
				size_t len = 0;
				snprintf(p, sizeof p, "%s%s", path_is_abs(tok[3]) ? "" : prefix, tok[3]);
				g.data = read_file(a, p, &len);
				g.len = (uint32_t)len;
				if (!g.data)
					errors++;
			} else {
				BAD("a segment's bytes are hex, fill or file, not '%s'", tok[2]);
			}
			s->seg[s->nseg++] = g;
		} else {
			BAD("unknown line '%s': a description has chip, entry, flash, revisions and segment "
			    "lines (docs/targets.md)", tok[0]);
		}
	}
	fclose(f);
	if (!errors && (!s->chip || !has_entry || !s->nseg)) {
		lineno = lineno ? lineno : 1;
		BAD("the description has no %s line", !s->chip ? "chip" : !has_entry ? "entry" : "segment");
	}
#undef BAD
	return errors;
}

/* The image a description makes, in a; NULL after reporting. */
static uint8_t *espimg_build(arena *a, const char *path, uint32_t *len, int *has_flash,
			     struct esp_flash_cfg *flash)
{
	static struct esp_image_spec s;
	char err[400];
	if (espimg_parse(a, path, &s, has_flash) != 0)
		return NULL;
	*flash = s.flash;
	uint8_t *b = esp_image_write(a, &s, len, err, sizeof err);
	if (!b)
		error_plain("%s: %s", path, err);
	return b;
}

/* The signature lines of a signed file after its image's dump; 1 when a
 * block does not verify (reported). */
static int print_sector(const char *name, const uint8_t *b, size_t n)
{
	static struct esp_sector sec;
	if (!esp_secure_read(b, n, &sec))
		return 0;
	esp_secure_print(&sec, stdout);
	if (esp_secure_ok(&sec))
		return 0;
	fflush(stdout);
	error_plain("%s: its signature does not verify", name);
	return 1;
}

int esp_cmd_build(const struct opts *o, int *rc)
{
	int desc = o->ninputs == 1 && ends_with(o->inputs[0], ".espimg");
	int bin = o->ninputs == 1 && o->secure && ends_with(o->inputs[0], ".bin");
	if (!desc && !bin)
		return 0;
	const char *in = o->inputs[0];
	arena a = {0};
	uint32_t len = 0;
	int hf;
	struct esp_flash_cfg fc;
	char out[ESP_PATH_MAX], err[400], note[64];
	static struct esp_image im;
	static struct signer sg;
	const uint8_t *b = NULL;
	size_t n = 0;
	*rc = signer_open(o, NULL, NULL, &sg);
	if (*rc != EXIT_OK)
		goto done;
	*rc = EXIT_ERRORS;
	if (desc) {
		b = espimg_build(&a, in, &len, &hf, &fc);
		n = len;
	} else {
		b = read_file(&a, in, &n);
	}
	if (b && sg.on && signer_apply(&a, &sg, base_name(in), &b, &n, 1, note, sizeof note) != 0)
		b = NULL;
	if (b && esp_image_read(b, n, &im, err, sizeof err) != 0) {
		error_plain(desc ? "%s: the image written does not read back: %s" : "%s is not an ESP "
			    "image: %s", in, err);
		b = NULL;
	}
	if (b) {
		if (o->output)
			snprintf(out, sizeof out, "%s", o->output);
		else
			snprintf(out, sizeof out, "%.*s%s", (int)(strlen(in) - (desc ? 7 : 4)), in,
				 desc ? ".bin" : ".signed.bin");
		*rc = EXIT_OK;
		if (strcmp(out, "-")) {
			FILE *f = fopen(out, "wb");
			int ok = f && fwrite(b, 1, n, f) == n;
			if (f && fclose(f) != 0)
				ok = 0;
			if (!ok) {
				error_plain("cannot write '%s': %s", out, strerror(errno));
				*rc = EXIT_USAGE;
			}
		}
		if (*rc == EXIT_OK) {
			const char *name = strcmp(out, "-") ? base_name(out) : "(not written)";
			esp_image_print(&im, name, stdout);
			if (print_sector(name, b, n) != 0)
				*rc = EXIT_ERRORS;
		}
	}
done:
	esp_secure_wipe_key(&sg.k);
	arena_free(&a);
	fflush(stdout);
	diag_summary();
	return 1;
}

/* ---- a project's gyr.toml (docs/esp.md §5) ------------------------------------------ */

struct esp_proj {
	char device[32], programmer[16];
	char app[ESP_PATH_MAX];
	char key[ESP_PATH_MAX];       /* [secure] key (docs/esp.md §13.4) */
	struct esp_flash_cfg flash;
	uint32_t nvs_size, app_size;
};

/* "24 KB", "1 MB", "4096", "0x6000" in bytes; 0 when v is not a size. */
static uint32_t size_of(const char *v)
{
	char *end;
	errno = 0;
	unsigned long long x = strtoull(v, &end, 0);
	if (end == v || errno)
		return 0;
	end += strspn(end, " ");
	if (!strcmp(end, "KB"))
		x *= 1024;
	else if (!strcmp(end, "MB"))
		x *= 1024 * 1024;
	else if (*end && strcmp(end, "B"))
		return 0;
	return x && x <= UINT32_MAX ? (uint32_t)x : 0;
}

/* Reads [target] device, [flash] programmer, [esp], [partitions] and
 * [secure] of PREFIXgyr.toml. With report, what is wrong in those three
 * is an error; returns their number, or -1 when there is no file. */
static int proj_read(const char *prefix, struct esp_proj *pj, int report)
{
	char path[ESP_PATH_MAX + 16], line[ESP_PATH_MAX + 256], sect[64] = "";
	int errors = 0, lineno = 0;
	memset(pj, 0, sizeof *pj);
	pj->flash = (struct esp_flash_cfg)ESP_FLASH_DEFAULT;
	pj->nvs_size = ESP_PT_NVS_SIZE;
	pj->app_size = ESP_APP_SIZE;
	snprintf(path, sizeof path, "%sgyr.toml", prefix);
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	while (fgets(line, sizeof line, f)) {
		char *s = line + strspn(line, " \t"), *eq, *v;
		lineno++;
		if (*s == '[') {
			char *e = strchr(s, ']');
			snprintf(sect, sizeof sect, "%.*s", e ? (int)(e - s - 1) : 0, s + 1);
			continue;
		}
		int esp = !strcmp(sect, "esp"), parts = !strcmp(sect, "partitions");
		int sec = !strcmp(sect, "secure");
		if ((!esp && !parts && !sec && strcmp(sect, "target") && strcmp(sect, "flash")) || *s == '#' ||
		    !(eq = strchr(s, '=')))
			continue;
		/* the key, and the value without quotes, comment and blanks */
		char *ke = eq;
		while (ke > s && (ke[-1] == ' ' || ke[-1] == '\t'))
			ke--;
		*ke = 0;
		v = eq + 1 + strspn(eq + 1, " \t");
		int quoted = *v == '"';
		if (quoted) {
			v++;
			v[strcspn(v, "\"\r\n")] = 0;
		} else {
			v[strcspn(v, "#\r\n")] = 0;
			for (size_t n = strlen(v); n && (v[n - 1] == ' ' || v[n - 1] == '\t'); n--)
				v[n - 1] = 0;
		}
		const char *bad = NULL;
		if (!strcmp(sect, "target") && !strcmp(s, "device")) {
			snprintf(pj->device, sizeof pj->device, "%s", v);
		} else if (!strcmp(sect, "flash") && !strcmp(s, "programmer")) {
			snprintf(pj->programmer, sizeof pj->programmer, "%s", v);
		} else if (esp && !strcmp(s, "app")) {
			snprintf(pj->app, sizeof pj->app, "%s", v);
		} else if (sec && !strcmp(s, "key")) {
			snprintf(pj->key, sizeof pj->key, "%s", v);
		} else if (sec) {
			bad = "unknown key in [secure]; expected key, the signing key's file";
		} else if (esp && !strcmp(s, "flash_mode")) {
			if (esp_parse_mode(v, &pj->flash.mode) != 0)
				bad = "[esp] flash_mode is \"qio\", \"qout\", \"dio\" or \"dout\"";
		} else if (esp && !strcmp(s, "flash_freq")) {
			if (esp_parse_freq(v, &pj->flash.freq) != 0)
				bad = "[esp] flash_freq is \"80m\", \"40m\", \"26m\" or \"20m\"";
		} else if (esp && !strcmp(s, "flash_size")) {
			if (esp_parse_size(v, &pj->flash.size) != 0)
				bad = "[esp] flash_size is \"1MB\", \"2MB\", \"4MB\", \"8MB\" or \"16MB\"";
		} else if (parts && (!strcmp(s, "nvs") || !strcmp(s, "app"))) {
			uint32_t z = size_of(v);
			if (!z)
				bad = "a partition's size is a number of bytes, or as in \"24 KB\" or \"1 MB\"";
			else
				*(s[0] == 'n' ? &pj->nvs_size : &pj->app_size) = z;
		} else if (esp) {
			bad = "unknown key in [esp]; expected app, flash_mode, flash_freq or flash_size";
		} else if (parts) {
			bad = "unknown key in [partitions]; expected nvs or app: gyr writes those two "
			      "partitions and nothing else";
		}
		if (bad && report)
			error_plain("%s:%d: %s, not %s = %s", path, lineno, bad, s, v);
		errors += bad != NULL;
	}
	fclose(f);
	return errors;
}

int esp_cmd_is_project(const char *dir)
{
	static struct esp_proj pj;
	char prefix[ESP_PATH_MAX];
	struct stat st;
	if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
		return 0;
	size_t n = strlen(dir);
	while (n > 1 && dir[n - 1] == '/')
		n--;
	snprintf(prefix, sizeof prefix, "%.*s/", (int)n, dir);
	return proj_read(prefix, &pj, 0) >= 0 && !strcmp(pj.programmer, "esp");
}

int esp_cmd_project_builds(const char *dir)
{
	static struct esp_proj pj;
	char prefix[ESP_PATH_MAX], main_mt[ESP_PATH_MAX + 16];
	struct stat st;
	if (!esp_cmd_is_project(dir))
		return 0;
	size_t n = strlen(dir);
	while (n > 1 && dir[n - 1] == '/')
		n--;
	snprintf(prefix, sizeof prefix, "%.*s/", (int)n, dir);
	snprintf(main_mt, sizeof main_mt, "%ssrc/main.gyr", prefix);
	return proj_read(prefix, &pj, 0) >= 0 && !pj.app[0] && stat(main_mt, &st) == 0;
}

/* ---- the plan and the flash (docs/esp.md §7, §9) --------------------------------------- */

struct plan {
	const struct esp_chip *chip;
	struct esp_flash_cfg flash;
	struct esp_flash_image img[ESP_FLASH_MAX_IMAGES];
	char note[ESP_FLASH_MAX_IMAGES][64];
	uint32_t n;
};

static int env_ms(const char *name, int dflt)
{
	const char *s = getenv(name);
	char *end;
	long v = s && *s ? strtol(s, &end, 10) : -1;
	return s && *s && !*end && v > 0 && v <= 600000 ? (int)v : dflt;
}

/* Checks the plan's ranges, prints it, and unless --dry-run flashes it.
 * The exit code. */
static int plan_run(const struct opts *o, const struct plan *pl)
{
	char ft[48], err[1200], found[700], why[700];
	uint32_t flash_bytes = esp_size_bytes(pl->flash.size);
	int bad = 0;
	for (uint32_t i = 0; i < pl->n; i++) {
		const struct esp_flash_image *im = &pl->img[i];
		if (im->offset % ESP_FLASH_SECTOR) {
			error_plain("flash: %s goes to 0x%" PRIx32 ", which is not a multiple of 4 KB (a flash "
				    "sector)", im->name, im->offset);
			bad = 1;
		} else if (!im->len || im->len > flash_bytes || im->offset > flash_bytes - im->len) {
			error_plain(im->len ? "flash: %s (%" PRIu32 " bytes at 0x%" PRIx32 ") runs past the "
				    "end of the %" PRIu32 " MB flash" : "flash: %s is empty", im->name, im->len,
				    im->offset, flash_bytes >> 20);
			bad = 1;
		}
		for (uint32_t k = 0; k < i && !bad; k++)
			if (im->offset < pl->img[k].offset + pl->img[k].len &&
			    pl->img[k].offset < im->offset + im->len) {
				error_plain("flash: %s at 0x%" PRIx32 " and %s at 0x%" PRIx32 " overlap", pl->img[k].name,
					    pl->img[k].offset, im->name, im->offset);
				bad = 1;
			}
	}
	if (bad)
		return EXIT_ERRORS;
	esp_flash_text(&pl->flash, ft, sizeof ft);
	printf("esp: plan for the %s, flash %s\n", pl->chip->title, ft);
	for (uint32_t i = 0; i < pl->n; i++) {
		const struct esp_flash_image *im = &pl->img[i];
		uint8_t m[MD5_LEN], h[SHA256_LEN];
		char mh[33], hh[65];
		md5(im->data, im->len, m);
		sha256(im->data, im->len, h);
		hex_of(mh, m, MD5_LEN);
		hex_of(hh, h, SHA256_LEN);
		printf("  0x%06" PRIx32 "  %-20s %8" PRIu32 " bytes  md5 %s  sha256 %s%s%s\n", im->offset,
		       im->name, im->len, mh, hh, pl->note[i][0] ? "  " : "", pl->note[i]);
	}
	fflush(stdout);
	if (o->dry_run) {
		printf("esp: --dry-run: no port is opened, nothing is written\n");
		return EXIT_OK;
	}
	const char *port = o->port ? o->port : getenv("GYR_PORT");
	if (!port || !*port) {
		if (cdc_choose(NULL, found, sizeof found, why, sizeof why) != 1) {
			error_plain("flash: %s", why);
			return EXIT_USAGE;
		}
		port = found;
	}
	const char *tr = getenv("GYR_ESP_TRACE"), *lines = getenv("GYR_ESP_LINES");
	struct esp_flash_opts fo = {
		.port = port, .chip = pl->chip, .flash_bytes = flash_bytes, .n = pl->n,
		.timeout_ms = env_ms("GYR_ESP_TIMEOUT_MS", ESP_TIMEOUT_MS), .log = stdout,
		.trace = tr && *tr && strcmp(tr, "0") ? stderr : NULL,
		.lines = lines && *lines ? lines : NULL,
	};
	memcpy(fo.img, pl->img, sizeof fo.img);
	if (esp_flash(&fo, err, sizeof err) != 0) {
		fflush(stdout);
		error_plain("flash: %s", err);
		return EXIT_ERRORS;
	}
	printf("esp: %u image%s written and verified on the %s\n", (unsigned)pl->n,
	       pl->n == 1 ? "" : "s", pl->chip->title);
	fflush(stdout);
	return EXIT_OK;
}

/* An application image read from b for the plan: checked, its dump
 * printed. 0, or 1 after reporting. */
static int check_image(const char *name, const uint8_t *b, size_t n, const struct esp_chip **chip,
		       const char *what, int print)
{
	static struct esp_image im;
	char err[400];
	if (esp_image_read(b, n, &im, err, sizeof err) != 0) {
		error_plain("flash: %s is not %s: %s", name, what, err);
		return 1;
	}
	if (print)
		esp_image_print(&im, name, stdout);
	if (print && print_sector(name, b, n) != 0)
		return 1;
	if (!esp_image_ok(&im)) {
		error_plain("flash: %s is damaged: its %s is not the one its bytes give", name,
			    im.checksum != im.checksum_calc ? "checksum" : "appended SHA-256");
		return 1;
	}
	if (!im.chip) {
		error_plain("flash: %s is for chip ID %u, which gyr does not know (the ESP32-C3 is 5, "
			    "the ESP32-C6 13)", name, im.chip_id);
		return 1;
	}
	if (*chip && *chip != im.chip) {
		error_plain("flash: %s is for the %s (chip ID %u), not the %s", name, im.chip->title,
			    im.chip_id, (*chip)->title);
		return 1;
	}
	*chip = im.chip;
	return 0;
}

/* check_image, and with --secure the image signed (or found signed by
 * the key) and its dump after that. */
static int take_image(arena *a, struct signer *sg, const char *name, const uint8_t **b, size_t *n,
		      const struct esp_chip **chip, const char *what, char *note, size_t notelen)
{
	char why[40];
	if (check_image(name, *b, *n, chip, what, !sg->on) != 0)
		return 1;
	if (!sg->on)
		return 0;
	if (signer_apply(a, sg, name, b, n, 0, why, sizeof why) != 0)
		return 1;
	size_t at = strlen(note);
	if (at && note[at - 1] == ')')
		snprintf(note + at - 1, notelen - at + 1, "; %s)", why);
	else
		snprintf(note, notelen, "(%s)", why);
	return check_image(name, *b, *n, chip, what, 1);
}

int esp_cmd_flash_project(const struct opts *o, const char *dir, const char *name,
			  const uint8_t *app, size_t app_len, char *fmt, size_t fmtlen)
{
	static struct esp_proj pj;
	static struct blobs bs;
	static struct plan pl;
	static struct signer sg;
	char prefix[ESP_PATH_MAX], path[2 * ESP_PATH_MAX], err[600];
	arena a = {0};
	int rc = EXIT_ERRORS;
	size_t dn = strlen(dir);
	while (dn > 1 && dir[dn - 1] == '/')
		dn--;
	snprintf(prefix, sizeof prefix, "%.*s/", (int)dn, dir);
	memset(&pl, 0, sizeof pl);
	if (proj_read(prefix, &pj, 1) != 0)
		return EXIT_ERRORS;
	const char *dev = o->target ? o->target : pj.device;
	const struct esp_chip *chip = esp_chip_by_name(dev);
	if (!chip) {
		error_plain(dev[0] ? "flash: '%s' is no ESP part gyr flashes (esp32c3, esp32c6)"
			    : "flash: no target part: give --target NAME or [target] device in %sgyr.toml",
			    dev[0] ? dev : prefix);
		return EXIT_ERRORS;
	}
	int sf = esp_size_freq_byte(chip, &pj.flash);
	if (sf < 0) {
		error_plain("flash: the %s has no flash frequency of %" PRIu32 " MHz ([esp] flash_freq)",
			    chip->title, esp_freq_mhz(pj.flash.freq));
		return EXIT_ERRORS;
	}
	if (!pj.app[0] && !app) {
		error_plain("flash: %sgyr.toml names no application image ([esp] app = \"FILE.bin\" or a "
			    ".espimg description) and the project has no src/main.gyr to build one from "
			    "(docs/targets.md)", prefix);
		return EXIT_ERRORS;
	}
	/* the blobs against gyr.lock (docs/esp.md §6) */
	if (blobs_check(prefix, o->locked, &bs) != 0)
		return EXIT_ERRORS;
	const struct blob *boot = NULL;
	int nboot = 0;
	for (int i = 0; i < bs.n; i++) {
		char sha[65];
		hex_of(sha, bs.b[i].sha256, SHA256_LEN);
		printf("blob %s: %" PRIu64 " bytes, sha256 %s (%s)\n", bs.b[i].path, bs.b[i].size, sha,
		       bs.b[i].recorded ? "as gyr.lock records" : o->dry_run ? "not in gyr.lock yet"
		       : "recorded in gyr.lock");
		if (!strcmp(base_name(bs.b[i].path), "bootloader.bin")) {
			boot = &bs.b[i];
			nboot++;
		}
	}
	if (nboot != 1) {
		error_plain(nboot ? "flash: [c] blobs of %sgyr.toml lists %d files named bootloader.bin: "
			    "one is the second-stage bootloader" : "flash: [c] blobs of %sgyr.toml lists "
			    "no bootloader.bin: the ROM loads a second-stage bootloader, a declared blob "
			    "(docs/targets.md)", prefix, nboot);
		return EXIT_ERRORS;
	}
	pl.chip = chip;
	pl.flash = pj.flash;
	/* --secure: the key (docs/esp.md §13.6) */
	rc = signer_open(o, pj.key, prefix, &sg);
	if (rc != EXIT_OK)
		goto out;
	rc = EXIT_ERRORS;
	/* the bootloader, its flash bytes set to the project's, then signed */
	size_t bn = 0, an = 0;
	snprintf(path, sizeof path, "%s%s", prefix, boot->path);
	uint8_t *bb = read_file(&a, path, &bn);
	const struct esp_chip *c = chip;
	if (!bb || check_image("bootloader.bin", bb, bn, &c, "a second-stage bootloader", !sg.on) != 0)
		goto out;
	if (!sg.on && chip->boot_offset + bn > ESP_PT_OFFSET) {
		error_plain("flash: the bootloader's %zu bytes at 0x%" PRIx32 " run into the partition "
			    "table at 0x%x", bn, chip->boot_offset, ESP_PT_OFFSET);
		goto out;
	}
	if (bb[2] != pj.flash.mode || bb[3] != sf) {
		snprintf(pl.note[0], sizeof pl.note[0], "(flash bytes %02x %02x -> %02x %02x)", bb[2],
			 bb[3], pj.flash.mode, (unsigned)sf);
		if (esp_image_set_flash(bb, bn, pj.flash.mode, (uint8_t)sf, err, sizeof err) != 0) {
			error_plain("flash: bootloader.bin: %s", err);
			goto out;
		}
	}
	const uint8_t *bf = bb;
	if (sg.on) {
		char why[40];
		size_t at = strlen(pl.note[0]);
		if (signer_apply(&a, &sg, "bootloader.bin", &bf, &bn, 0, why, sizeof why) != 0 ||
		    check_image("bootloader.bin", bf, bn, &c, "a second-stage bootloader", 1) != 0)
			goto out;
		if (at)
			snprintf(pl.note[0] + at - 1, sizeof pl.note[0] - at + 1, "; %s)", why);
		else
			snprintf(pl.note[0], sizeof pl.note[0], "(%s)", why);
		if (chip->boot_offset + bn > ESP_PT_OFFSET) {
			error_plain("flash: the signed bootloader's %zu bytes at 0x%" PRIx32 " (its "
				    "signature sector included) run into the partition table at 0x%x", bn,
				    chip->boot_offset, ESP_PT_OFFSET);
			goto out;
		}
	}
	pl.img[0] = (struct esp_flash_image){"bootloader.bin", chip->boot_offset, bf, (uint32_t)bn};
	/* the partition table */
	struct esp_part parts[2];
	static struct esp_ptable pt;
	uint8_t *tb = arena_alloc(&a, ESP_PT_BYTES);
	if (esp_ptable_layout(parts, pj.nvs_size, pj.app_size, esp_size_bytes(pj.flash.size), err,
			      sizeof err) != 0) {
		error_plain("flash: %sgyr.toml: %s", prefix, err);
		goto out;
	}
	esp_ptable_write(tb, parts, 2);
	if (esp_ptable_read(tb, ESP_PT_BYTES, &pt, err, sizeof err) != 0) {
		error_plain("flash: the partition table written does not read back: %s", err);
		goto out;
	}
	esp_ptable_print(&pt, "partition table", stdout);
	pl.img[1] = (struct esp_flash_image){"partition table", ESP_PT_OFFSET, tb, ESP_PT_BYTES};
	/* the application: the caller's, else [esp] app */
	const uint8_t *ab = app;
	an = app_len;
	snprintf(path, sizeof path, "%s%s", path_is_abs(pj.app) ? "" : prefix, pj.app);
	if (app) {
		snprintf(pj.app, sizeof pj.app, "%s", name);
		snprintf(path, sizeof path, "%s", name);
	} else if (ends_with(path, ".espimg")) {
		uint32_t len = 0;
		int hf = 0;
		struct esp_flash_cfg fc;
		ab = espimg_build(&a, path, &len, &hf, &fc);
		an = len;
		if (ab && hf && memcmp(&fc, &pj.flash, sizeof fc)) {
			char t1[48], t2[48];
			esp_flash_text(&fc, t1, sizeof t1);
			esp_flash_text(&pj.flash, t2, sizeof t2);
			error_plain("flash: %s says flash %s, and [esp] of %sgyr.toml %s", path, t1, prefix, t2);
			goto out;
		}
	} else {
		ab = read_file(&a, path, &an);
	}
	static char app_name[256];
	if (snprintf(app_name, sizeof app_name, "%s", base_name(pj.app)) >= (int)sizeof app_name) {
		error_plain("flash: the application's file name %s is longer than %d bytes",
			    base_name(pj.app), (int)sizeof app_name - 1);
		goto out;
	}
	if (ends_with(app_name, ".espimg"))
		snprintf(app_name + strlen(app_name) - 7, 8, ".bin");
	if (!ab || take_image(&a, &sg, app_name, &ab, &an, &c, "an application image", pl.note[2],
			      sizeof pl.note[2]) != 0)
		goto out;
	if (an > pj.app_size) {
		error_plain("flash: %s has %zu bytes%s, and its partition %" PRIu32 " ([partitions] app)",
			    app_name, an, sg.on ? " with its signature sector" : "", pj.app_size);
		goto out;
	}
	pl.img[2] = (struct esp_flash_image){app_name, ESP_APP_OFFSET, ab, (uint32_t)an};
	pl.n = 3;
	if (!o->dry_run && blobs_write_lock(prefix, &bs, err, sizeof err) != 0) {
		error_plain("flash: %s", err);
		goto out;
	}
	rc = plan_run(o, &pl);
	/* the log table beside the application image */
	size_t pn = strlen(path), ext = ends_with(path, ".espimg") ? 7 : ends_with(path, ".bin") ? 4 : 0;
	snprintf(fmt, fmtlen, "%.*s.fmt", (int)(pn - ext), path);
out:
	esp_secure_wipe_key(&sg.k);
	arena_free(&a);
	return rc;
}

/* gyr flash IMAGE.bin, and OFFSET=FILE... */
static int flash_files(const struct opts *o, char *fmt, size_t fmtlen)
{
	static struct plan pl;
	static struct signer sg;
	arena a = {0};
	int rc = EXIT_ERRORS;
	const struct esp_chip *chip = NULL;
	memset(&pl, 0, sizeof pl);
	pl.flash = (struct esp_flash_cfg)ESP_FLASH_DEFAULT;
	fmt[0] = 0;
	rc = signer_open(o, NULL, NULL, &sg);
	if (rc != EXIT_OK)
		goto out;
	rc = EXIT_ERRORS;
	if (o->target && !(chip = esp_chip_by_name(o->target))) {
		error_plain("flash: '%s' is no ESP part gyr flashes (esp32c3, esp32c6)", o->target);
		goto out;
	}
	if (o->ninputs > ESP_FLASH_MAX_IMAGES) {
		error_plain("flash: more than ESP_FLASH_MAX_IMAGES = %d files", ESP_FLASH_MAX_IMAGES);
		goto out;
	}
	for (int k = 0; k < o->ninputs; k++) {
		const char *in = o->inputs[k], *eq = strchr(in, '='), *file = eq ? eq + 1 : in;
		uint32_t off = ESP_APP_OFFSET;
		char num[32];
		size_t n = 0;
		snprintf(num, sizeof num, "%.*s", eq ? (int)(eq - in) : 0, in);
		if (eq && parse_u32(num, &off) != 0) {
			error_plain("flash: '%s' is not OFFSET=FILE (as in 0x10000=app.bin)", in);
			goto out;
		}
		if (!eq && !ends_with(in, ".bin")) {
			error_plain("flash: with the esp programmer, '%s' is neither a project directory, an "
				    "application image (.bin) nor OFFSET=FILE", in);
			goto out;
		}
		const uint8_t *b = read_file(&a, file, &n);
		if (!b)
			goto out;
		static struct esp_image im;
		char err[400], *note = pl.note[pl.n];
		/* an image is checked and names the chip; another file goes as it is */
		if (!eq) {
			if (take_image(&a, &sg, base_name(file), &b, &n, &chip, "an application image", note,
				       sizeof pl.note[0]) != 0)
				goto out;
			if (!fmt[0])
				snprintf(fmt, fmtlen, "%.*s.fmt", (int)(strlen(file) - 4), file);
		} else if (esp_image_read(b, n, &im, err, sizeof err) == 0 && im.chip) {
			if (take_image(&a, &sg, base_name(file), &b, &n, &chip, "an image", note,
				       sizeof pl.note[0]) != 0)
				goto out;
			if (off == ESP_APP_OFFSET && !fmt[0] && ends_with(file, ".bin"))
				snprintf(fmt, fmtlen, "%.*s.fmt", (int)(strlen(file) - 4), file);
		} else if (off == ESP_PT_OFFSET) {
			static struct esp_ptable pt;
			if (esp_ptable_read(b, n, &pt, err, sizeof err) != 0) {
				error_plain("flash: %s at 0x%x is not a partition table: %s", file, ESP_PT_OFFSET,
					    err);
				goto out;
			}
			esp_ptable_print(&pt, base_name(file), stdout);
		}
		pl.img[pl.n++] = (struct esp_flash_image){base_name(file), off, b, (uint32_t)n};
	}
	if (!chip) {
		error_plain("flash: nothing names the chip: give --target esp32c3 or esp32c6 (no file is "
			    "an image that says)");
		goto out;
	}
	pl.chip = chip;
	rc = plan_run(o, &pl);
out:
	esp_secure_wipe_key(&sg.k);
	arena_free(&a);
	return rc;
}

int esp_cmd_flash(const struct opts *o, int *rc, char *fmt, size_t fmtlen)
{
	int esp = o->programmer && !strcmp(o->programmer, "esp"), files = 0, proj = 0;
	for (int k = 0; k < o->ninputs; k++) {
		const char *in = o->inputs[k], *eq = strchr(in, '=');
		if (ends_with(in, ".bin") || (eq && isdigit((unsigned char)in[0])))
			files++;
		else if (esp_cmd_is_project(in))
			proj++;
	}
	if (!esp && !files && !proj)
		return 0;
	fmt[0] = 0;
	if (o->programmer && !esp) {
		error_plain("flash: %s is flashed with the esp programmer (the ROM loader's serial "
			    "protocol, docs/targets.md), not '%s'", proj ? "the project's part"
			    : "an ESP image", o->programmer);
		*rc = EXIT_USAGE;
	} else if (!o->ninputs) {
		error_plain("flash: no program given (a project directory, an application image or "
			    "OFFSET=FILE)");
		*rc = EXIT_USAGE;
	} else if (o->ninputs == 1 && !files) {
		struct stat st;
		if (stat(o->inputs[0], &st) == 0 && S_ISDIR(st.st_mode)) {
			*rc = esp_cmd_flash_project(o, o->inputs[0], NULL, NULL, 0, fmt, fmtlen);
		} else {
			error_plain("flash: with the esp programmer, '%s' is neither a project directory, an "
				    "application image (.bin) nor OFFSET=FILE", o->inputs[0]);
			*rc = EXIT_USAGE;
		}
	} else if (proj) {
		error_plain("flash: a project directory or image files, not both");
		*rc = EXIT_USAGE;
	} else {
		*rc = flash_files(o, fmt, fmtlen);
	}
	fflush(stdout);
	return 1;
}

/* ---- the application image of a compiled program (docs/esp.md §12) ------------------- */

uint8_t *esp_cmd_app_image(arena *a, const struct thumb_image *img, const char *chip_name, uint32_t entry,
			   uint32_t *len, char *err, size_t errlen)
{
	static struct esp_image_spec sp;
	struct thumb_run run[2];
	memset(&sp, 0, sizeof sp);
	sp.chip = esp_chip_by_name(chip_name);
	if (!sp.chip) {
		snprintf(err, errlen, "the %s is no ESP chip gyr makes images for (esp32c3, esp32c6)", chip_name);
		return NULL;
	}
	sp.entry = entry;
	sp.flash = (struct esp_flash_cfg)ESP_FLASH_DEFAULT;
	sp.min_rev = 0;
	sp.max_rev = ESP_REV_ANY;
	/* each run of the image a segment at its bus address: the code in IROM,
	 * the flash data in DROM where it is read there (docs/rv32.md §2.1);
	 * the writer orders them and pads each to a multiple of 4 */
	for (uint32_t k = 0, n = thumb_image_runs(img, run); k < n; k++) {
		uint32_t l = (run[k].len + 3) & ~3u;
		uint8_t *b = arena_alloc(a, l ? l : 4);
		memset(b, 0, l ? l : 4);
		memcpy(b, run[k].bytes, run[k].len);
		sp.seg[sp.nseg++] = (struct esp_segment){.addr = run[k].addr, .data = b, .len = l};
	}
	/* never without a DROM segment where the part reads its flash data
	 * through a data window: Espressif's bootloader maps that window and
	 * enables its bus from the image's DROM segment (docs/esp.md §12), so a
	 * program without flash data gets one word of zeros there */
	if (img->ro_addr && sp.nseg == 1) {
		uint8_t *z = arena_alloc(a, 4);
		memset(z, 0, 4);
		sp.seg[sp.nseg++] = (struct esp_segment){.addr = img->ro_addr, .data = z, .len = 4};
	}
	return esp_image_write(a, &sp, len, err, errlen);
}
