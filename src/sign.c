/* Ad-hoc Apple Silicon Mach-O code signer and verifier (Phase 4, Task 82). */

#define _POSIX_C_SOURCE 200809L

#include "sign.h"
#include "sha256.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Minimal Mach-O 64-bit constants needed by the signer/verifier so sign.c
 * remains independent of host OS headers. */
#define SIGN_MH_MAGIC_64         0xfeedfacfu
#define SIGN_MH_EXECUTE          2u
#define SIGN_LC_SEGMENT_64       0x19u
#define SIGN_LC_CODE_SIGNATURE   0x1du
#define SIGN_S_ZEROFILL          0x1u
#define SIGN_MACHO_PAGE_SIZE     0x4000ULL /* 16 KB on Apple Silicon */
#define SIGN_MH_HEADER_SIZE      32u
#define SIGN_SEG64_CMD_SIZE      72u
#define SIGN_SECT64_SIZE         80u
#define SIGN_LINKEDIT_DATA_SIZE  16u

static uint32_t get32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static void put32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint64_t get64_le(const uint8_t *p)
{
	return (uint64_t)get32_le(p) | ((uint64_t)get32_le(p + 4) << 32);
}

static void put64_le(uint8_t *p, uint64_t v)
{
	put32_le(p, (uint32_t)v);
	put32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get32_be(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
	       (uint32_t)p[3];
}

static void put32_be(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint64_t get64_be(const uint8_t *p)
{
	return ((uint64_t)get32_be(p) << 32) | (uint64_t)get32_be(p + 4);
}

static void put64_be(uint8_t *p, uint64_t v)
{
	put32_be(p, (uint32_t)(v >> 32));
	put32_be(p + 4, (uint32_t)v);
}

static uint64_t align_up64(uint64_t v, uint64_t align)
{
	assert(align > 0 && (align & (align - 1)) == 0);
	return (v + align - 1) & ~(align - 1);
}

static const char *effective_ident(const char *ident)
{
	return (ident && ident[0] != '\0') ? ident : "a.out";
}

size_t macho_sign_size(uint64_t code_limit, const char *ident)
{
	const char *id = effective_ident(ident);
	size_t ident_len = strlen(id) + 1;
	uint64_t n_slots = (code_limit + CS_PAGE_SIZE - 1) / CS_PAGE_SIZE;
	uint64_t cd_size = (uint64_t)CS_CD_HEADER_SIZE + (uint64_t)ident_len +
			   n_slots * CS_HASHSIZE_SHA256;
	uint64_t sb_size = (uint64_t)CS_SUPERBLOB_HEADER_SIZE + cd_size;
	return (size_t)align_up64(sb_size, 16);
}

int macho_sign_blob(const uint8_t *image, uint64_t code_limit, uint64_t exec_seg_base,
		    uint64_t exec_seg_limit, uint64_t exec_seg_flags, const char *ident,
		    uint8_t *out, size_t out_cap, size_t *out_len)
{
	if (!image || !out || code_limit == 0)
		return -1;

	const char *id = effective_ident(ident);
	size_t ident_len = strlen(id) + 1;
	uint64_t n_slots64 = (code_limit + CS_PAGE_SIZE - 1) / CS_PAGE_SIZE;
	if (n_slots64 > UINT32_MAX)
		return -1;

	uint32_t n_slots = (uint32_t)n_slots64;
	uint64_t hash_off64 = (uint64_t)CS_CD_HEADER_SIZE + (uint64_t)ident_len;
	uint64_t cd_size64 = hash_off64 + (uint64_t)n_slots * CS_HASHSIZE_SHA256;
	uint64_t sb_size64 = (uint64_t)CS_SUPERBLOB_HEADER_SIZE + cd_size64;
	uint64_t total64 = align_up64(sb_size64, 16);

	if (sb_size64 > UINT32_MAX || total64 > (uint64_t)out_cap)
		return -1;

	uint32_t cd_size = (uint32_t)cd_size64;
	uint32_t sb_size = (uint32_t)sb_size64;
	uint32_t hash_off = (uint32_t)hash_off64;

	memset(out, 0, (size_t)total64);

	/* CS_SuperBlob header (12 bytes) + 1 CS_BlobIndex (8 bytes). */
	put32_be(out + 0, CS_MAGIC_EMBEDDED_SIGNATURE);
	put32_be(out + 4, sb_size);
	put32_be(out + 8, 1u);
	put32_be(out + 12, CS_SLOT_CODEDIRECTORY);
	put32_be(out + 16, CS_SUPERBLOB_HEADER_SIZE);

	/* CS_CodeDirectory (version 0x20400, 88-byte header). */
	uint8_t *cd = out + CS_SUPERBLOB_HEADER_SIZE;
	put32_be(cd + 0, CS_MAGIC_CODEDIRECTORY);
	put32_be(cd + 4, cd_size);
	put32_be(cd + 8, CS_CD_VERSION);
	put32_be(cd + 12, CS_FLAGS_ADHOC_LINKER);
	put32_be(cd + 16, hash_off);
	put32_be(cd + 20, CS_CD_HEADER_SIZE);
	put32_be(cd + 24, 0u); /* nSpecialSlots */
	put32_be(cd + 28, n_slots);
	put32_be(cd + 32, code_limit <= UINT32_MAX ? (uint32_t)code_limit : 0u);
	cd[36] = (uint8_t)CS_HASHSIZE_SHA256;
	cd[37] = (uint8_t)CS_HASHTYPE_SHA256;
	cd[38] = 0u; /* platform */
	cd[39] = (uint8_t)CS_PAGE_SHIFT;
	put32_be(cd + 40, 0u); /* spare2 */
	put32_be(cd + 44, 0u); /* scatterOffset */
	put32_be(cd + 48, 0u); /* teamOffset */
	put32_be(cd + 52, 0u); /* spare3 */
	put64_be(cd + 56, code_limit > UINT32_MAX ? code_limit : 0ULL);
	put64_be(cd + 64, exec_seg_base);
	put64_be(cd + 72, exec_seg_limit);
	put64_be(cd + 80, exec_seg_flags);

	/* Identifier (NUL-terminated). */
	memcpy(cd + CS_CD_HEADER_SIZE, id, ident_len);

	/* SHA-256 hash of every 4 KB page in image[0 .. code_limit). */
	uint8_t *slot = cd + hash_off;
	for (uint32_t i = 0; i < n_slots; i++) {
		uint64_t off = (uint64_t)i * CS_PAGE_SIZE;
		uint64_t rem = code_limit - off;
		size_t chunk = rem > CS_PAGE_SIZE ? CS_PAGE_SIZE : (size_t)rem;
		sha256(image + off, chunk, slot + (size_t)i * CS_HASHSIZE_SHA256);
	}

	if (out_len)
		*out_len = (size_t)total64;
	return 0;
}

/* Parsed Mach-O summary used by macho_sign_buf and macho_verify_signature. */
struct sign_macho_info {
	uint32_t filetype;
	uint32_t ncmds;
	uint32_t sizeofcmds;

	int has_text;
	uint64_t text_fileoff;
	uint64_t text_filesize;

	int has_linkedit;
	size_t linkedit_cmd_off;
	uint64_t linkedit_fileoff;
	uint64_t linkedit_filesize;

	int has_sig;
	size_t sig_cmd_off;
	uint32_t sig_dataoff;
	uint32_t sig_datasize;

	size_t first_data_off;
};

static int parse_macho_info(const uint8_t *buf, size_t len, struct sign_macho_info *info,
			    char *err, size_t errlen)
{
	memset(info, 0, sizeof(*info));
	info->first_data_off = len;

	if (!buf || len < SIGN_MH_HEADER_SIZE) {
		if (err && errlen)
			snprintf(err, errlen, "mach-o buffer too small (%zu bytes)", len);
		return -1;
	}

	uint32_t magic = get32_le(buf + 0);
	if (magic != SIGN_MH_MAGIC_64) {
		if (err && errlen)
			snprintf(err, errlen, "not a 64-bit Mach-O file (magic 0x%08x)", magic);
		return -1;
	}

	info->filetype = get32_le(buf + 12);
	info->ncmds = get32_le(buf + 16);
	info->sizeofcmds = get32_le(buf + 20);

	if ((size_t)info->sizeofcmds > len - SIGN_MH_HEADER_SIZE) {
		if (err && errlen)
			snprintf(err, errlen, "Mach-O load commands exceed file length");
		return -1;
	}

	size_t off = SIGN_MH_HEADER_SIZE;
	size_t cmds_end = SIGN_MH_HEADER_SIZE + (size_t)info->sizeofcmds;

	for (uint32_t i = 0; i < info->ncmds; i++) {
		if (off + 8 > cmds_end) {
			if (err && errlen)
				snprintf(err, errlen, "truncated Mach-O load command %u", i);
			return -1;
		}
		uint32_t cmd = get32_le(buf + off);
		uint32_t cmdsize = get32_le(buf + off + 4);
		if (cmdsize < 8 || cmdsize > cmds_end - off) {
			if (err && errlen)
				snprintf(err, errlen, "invalid load command %u size (%u)", i,
					 cmdsize);
			return -1;
		}

		if (cmd == SIGN_LC_SEGMENT_64) {
			if (cmdsize < SIGN_SEG64_CMD_SIZE) {
				if (err && errlen)
					snprintf(err, errlen, "truncated LC_SEGMENT_64 command");
				return -1;
			}
			const char *segname = (const char *)(buf + off + 8);
			uint64_t fileoff = get64_le(buf + off + 40);
			uint64_t filesize = get64_le(buf + off + 48);
			uint32_t nsects = get32_le(buf + off + 64);

			if ((uint64_t)SIGN_SEG64_CMD_SIZE + (uint64_t)nsects * SIGN_SECT64_SIZE >
			    cmdsize) {
				if (err && errlen)
					snprintf(err, errlen,
						 "LC_SEGMENT_64 section table overflows cmdsize");
				return -1;
			}

			if (strncmp(segname, "__TEXT", 16) == 0) {
				info->has_text = 1;
				info->text_fileoff = fileoff;
				info->text_filesize = filesize;
			} else if (strncmp(segname, "__LINKEDIT", 16) == 0) {
				info->has_linkedit = 1;
				info->linkedit_cmd_off = off;
				info->linkedit_fileoff = fileoff;
				info->linkedit_filesize = filesize;
				if (fileoff > 0 && fileoff < info->first_data_off)
					info->first_data_off = (size_t)fileoff;
			}

			for (uint32_t s = 0; s < nsects; s++) {
				size_t soff = off + SIGN_SEG64_CMD_SIZE +
					      (size_t)s * SIGN_SECT64_SIZE;
				uint64_t sect_size = get64_le(buf + soff + 40);
				uint32_t sect_off = get32_le(buf + soff + 48);
				uint32_t sect_flags = get32_le(buf + soff + 64);
				if ((sect_flags & 0xffu) != SIGN_S_ZEROFILL && sect_size > 0 &&
				    sect_off > 0 && sect_off < info->first_data_off) {
					info->first_data_off = sect_off;
				}
			}
		} else if (cmd == SIGN_LC_CODE_SIGNATURE) {
			if (cmdsize < SIGN_LINKEDIT_DATA_SIZE) {
				if (err && errlen)
					snprintf(err, errlen, "truncated LC_CODE_SIGNATURE");
				return -1;
			}
			info->has_sig = 1;
			info->sig_cmd_off = off;
			info->sig_dataoff = get32_le(buf + off + 8);
			info->sig_datasize = get32_le(buf + off + 12);
		}

		off += cmdsize;
	}

	return 0;
}

int macho_sign_buf(arena *a, const uint8_t *in, size_t in_len, const char *ident, uint8_t **out,
		   size_t *out_len, char *err, size_t errlen)
{
	if (!a || !in || !out || !out_len) {
		if (err && errlen)
			snprintf(err, errlen, "invalid arguments to macho_sign_buf");
		return -1;
	}

	struct sign_macho_info info;
	if (parse_macho_info(in, in_len, &info, err, errlen) != 0)
		return -1;

	if (!info.has_text) {
		if (err && errlen)
			snprintf(err, errlen, "Mach-O has no __TEXT segment");
		return -1;
	}
	if (!info.has_linkedit) {
		if (err && errlen)
			snprintf(err, errlen, "Mach-O has no __LINKEDIT segment");
		return -1;
	}

	size_t copy_len = 0;
	uint64_t sig_off = 0;
	size_t new_sig_cmd_off = 0;

	if (info.has_sig) {
		if ((uint64_t)info.sig_dataoff < info.linkedit_fileoff ||
		    (size_t)info.sig_dataoff > in_len) {
			if (err && errlen)
				snprintf(err, errlen,
					 "existing LC_CODE_SIGNATURE offset (%u) out of range",
					 info.sig_dataoff);
			return -1;
		}
		copy_len = info.sig_dataoff;
		sig_off = align_up64((uint64_t)copy_len, 16);
		new_sig_cmd_off = info.sig_cmd_off;
	} else {
		size_t cmds_end = SIGN_MH_HEADER_SIZE + (size_t)info.sizeofcmds;
		if (cmds_end + SIGN_LINKEDIT_DATA_SIZE > info.first_data_off) {
			if (err && errlen)
				snprintf(err, errlen,
					 "no header padding to insert LC_CODE_SIGNATURE");
			return -1;
		}
		copy_len = in_len;
		sig_off = align_up64((uint64_t)copy_len, 16);
		new_sig_cmd_off = cmds_end;
	}

	if (sig_off > UINT32_MAX) {
		if (err && errlen)
			snprintf(err, errlen, "signature offset exceeds 32-bit linkedit_data_command");
		return -1;
	}

	const char *id = effective_ident(ident);
	size_t sig_size = macho_sign_size(sig_off, id);
	if (sig_size > UINT32_MAX) {
		if (err && errlen)
			snprintf(err, errlen, "signature blob exceeds 32-bit datasize");
		return -1;
	}

	uint64_t total64 = sig_off + (uint64_t)sig_size;
	if (total64 > (uint64_t)SIZE_MAX) {
		if (err && errlen)
			snprintf(err, errlen, "signed Mach-O size overflow");
		return -1;
	}

	uint8_t *buf = arena_alloc(a, (size_t)total64);
	memcpy(buf, in, copy_len);

	/* Update header if LC_CODE_SIGNATURE is being newly appended. */
	if (!info.has_sig) {
		put32_le(buf + 16, info.ncmds + 1u);
		put32_le(buf + 20, info.sizeofcmds + SIGN_LINKEDIT_DATA_SIZE);
		put32_le(buf + new_sig_cmd_off + 0, SIGN_LC_CODE_SIGNATURE);
		put32_le(buf + new_sig_cmd_off + 4, SIGN_LINKEDIT_DATA_SIZE);
	}
	put32_le(buf + new_sig_cmd_off + 8, (uint32_t)sig_off);
	put32_le(buf + new_sig_cmd_off + 12, (uint32_t)sig_size);

	/* Update __LINKEDIT filesize and vmsize before hashing page 0. */
	uint64_t le_filesize = total64 - info.linkedit_fileoff;
	uint64_t le_vmsize = align_up64(le_filesize, SIGN_MACHO_PAGE_SIZE);
	if (le_vmsize < SIGN_MACHO_PAGE_SIZE)
		le_vmsize = SIGN_MACHO_PAGE_SIZE;
	put64_le(buf + info.linkedit_cmd_off + 32, le_vmsize);
	put64_le(buf + info.linkedit_cmd_off + 48, le_filesize);

	uint64_t exec_flags = (info.filetype == SIGN_MH_EXECUTE) ? CS_EXECSEG_MAIN_BINARY : 0ULL;
	size_t written = 0;
	if (macho_sign_blob(buf, sig_off, info.text_fileoff, info.text_filesize, exec_flags, id,
			    buf + sig_off, sig_size, &written) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "failed to encode code signature blob");
		return -1;
	}
	assert(written == sig_size);

	*out = buf;
	*out_len = (size_t)total64;
	return 0;
}

static const char *path_basename(const char *path)
{
	const char *base = path;
	for (const char *p = path; *p; p++) {
		if (*p == '/' || *p == '\\')
			base = p + 1;
	}
	return base[0] ? base : "a.out";
}

int macho_sign_file(const char *path, const char *ident, char *err, size_t errlen)
{
	if (!path || !path[0]) {
		if (err && errlen)
			snprintf(err, errlen, "empty path to macho_sign_file");
		return -1;
	}

	FILE *fp = fopen(path, "rb");
	if (!fp) {
		if (err && errlen)
			snprintf(err, errlen, "cannot open '%s': %s", path, strerror(errno));
		return -1;
	}

	if (fseek(fp, 0, SEEK_END) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "cannot seek '%s': %s", path, strerror(errno));
		fclose(fp);
		return -1;
	}
	long fsize = ftell(fp);
	if (fsize <= 0) {
		if (err && errlen)
			snprintf(err, errlen, "empty or unreadable Mach-O file '%s'", path);
		fclose(fp);
		return -1;
	}
	if (fseek(fp, 0, SEEK_SET) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "cannot rewind '%s': %s", path, strerror(errno));
		fclose(fp);
		return -1;
	}

#if !defined(_WIN32)
	struct stat st;
	int have_mode = (stat(path, &st) == 0);
#endif

	arena a = {0};
	size_t in_len = (size_t)fsize;
	uint8_t *in_buf = arena_alloc(&a, in_len);
	if (fread(in_buf, 1, in_len, fp) != in_len) {
		if (err && errlen)
			snprintf(err, errlen, "short read on '%s'", path);
		fclose(fp);
		arena_free(&a);
		return -1;
	}
	fclose(fp);

	const char *use_ident = (ident && ident[0] != '\0') ? ident : path_basename(path);
	uint8_t *signed_buf = NULL;
	size_t signed_len = 0;
	if (macho_sign_buf(&a, in_buf, in_len, use_ident, &signed_buf, &signed_len, err, errlen) !=
	    0) {
		arena_free(&a);
		return -1;
	}

	/* Write to a sibling temporary path and rename atomically so the kernel
	 * gets a fresh vnode and does not reuse a cached code signature. */
	size_t path_len = strlen(path);
	static const char suffix[] = ".mote_sign.tmp";
	char *tmp_path = arena_alloc(&a, path_len + sizeof(suffix));
	memcpy(tmp_path, path, path_len);
	memcpy(tmp_path + path_len, suffix, sizeof(suffix));

	FILE *out_fp = fopen(tmp_path, "wb");
	if (!out_fp) {
		if (err && errlen)
			snprintf(err, errlen, "cannot create '%s': %s", tmp_path, strerror(errno));
		arena_free(&a);
		return -1;
	}
	if (fwrite(signed_buf, 1, signed_len, out_fp) != signed_len || fflush(out_fp) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "write failed on '%s': %s", tmp_path,
				 strerror(errno));
		fclose(out_fp);
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}
	if (fclose(out_fp) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "close failed on '%s': %s", tmp_path,
				 strerror(errno));
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}

#if !defined(_WIN32)
	if (have_mode)
		(void)chmod(tmp_path, st.st_mode & 07777);
#endif

	if (rename(tmp_path, path) != 0) {
		if (err && errlen)
			snprintf(err, errlen, "rename '%s' -> '%s' failed: %s", tmp_path, path,
				 strerror(errno));
		remove(tmp_path);
		arena_free(&a);
		return -1;
	}

	arena_free(&a);
	return 0;
}

int macho_verify_signature(const uint8_t *buf, size_t len, FILE *out, char *err, size_t errlen)
{
	struct sign_macho_info info;
	if (parse_macho_info(buf, len, &info, err, errlen) != 0)
		return -1;

	if (!info.has_sig) {
		if (err && errlen)
			snprintf(err, errlen, "Mach-O has no LC_CODE_SIGNATURE load command");
		return -1;
	}

	if ((uint64_t)info.sig_dataoff + (uint64_t)info.sig_datasize > (uint64_t)len ||
	    info.sig_datasize < 12) {
		if (err && errlen)
			snprintf(err, errlen,
				 "LC_CODE_SIGNATURE range [%u, +%u) out of bounds (file %zu)",
				 info.sig_dataoff, info.sig_datasize, len);
		return -1;
	}

	const uint8_t *sb = buf + info.sig_dataoff;
	uint32_t sb_cap = info.sig_datasize;
	uint32_t sb_magic = get32_be(sb + 0);
	uint32_t sb_len = get32_be(sb + 4);
	uint32_t sb_count = get32_be(sb + 8);

	if (sb_magic != CS_MAGIC_EMBEDDED_SIGNATURE) {
		if (err && errlen)
			snprintf(err, errlen, "bad CS_SuperBlob magic 0x%08x", sb_magic);
		return -1;
	}
	if (sb_len < 12 || sb_len > sb_cap || (uint64_t)12 + (uint64_t)sb_count * 8 > sb_len) {
		if (err && errlen)
			snprintf(err, errlen, "corrupt CS_SuperBlob length/count (%u / %u)", sb_len,
				 sb_count);
		return -1;
	}

	int found_cd = 0;
	uint32_t cd_off = 0;
	for (uint32_t i = 0; i < sb_count; i++) {
		uint32_t btype = get32_be(sb + 12 + (size_t)i * 8);
		uint32_t boff = get32_be(sb + 16 + (size_t)i * 8);
		if (btype == CS_SLOT_CODEDIRECTORY) {
			found_cd = 1;
			cd_off = boff;
			break;
		}
	}
	if (!found_cd) {
		if (err && errlen)
			snprintf(err, errlen, "CS_SuperBlob has no CodeDirectory slot");
		return -1;
	}
	if (cd_off >= sb_len || sb_len - cd_off < 44) {
		if (err && errlen)
			snprintf(err, errlen, "CodeDirectory offset %u out of bounds", cd_off);
		return -1;
	}

	const uint8_t *cd = sb + cd_off;
	uint32_t cd_magic = get32_be(cd + 0);
	uint32_t cd_len = get32_be(cd + 4);
	uint32_t cd_version = get32_be(cd + 8);
	uint32_t cd_flags = get32_be(cd + 12);
	uint32_t hash_off = get32_be(cd + 16);
	uint32_t ident_off = get32_be(cd + 20);
	uint32_t n_special = get32_be(cd + 24);
	uint32_t n_code = get32_be(cd + 28);
	uint32_t code_limit32 = get32_be(cd + 32);
	uint8_t hash_size = cd[36];
	uint8_t hash_type = cd[37];
	uint8_t page_shift = cd[39];

	if (cd_magic != CS_MAGIC_CODEDIRECTORY) {
		if (err && errlen)
			snprintf(err, errlen, "bad CodeDirectory magic 0x%08x", cd_magic);
		return -1;
	}
	if (cd_len < 44 || cd_len > sb_len - cd_off) {
		if (err && errlen)
			snprintf(err, errlen, "CodeDirectory length %u exceeds SuperBlob", cd_len);
		return -1;
	}
	if (hash_type != CS_HASHTYPE_SHA256 || hash_size != CS_HASHSIZE_SHA256) {
		if (err && errlen)
			snprintf(err, errlen, "unsupported CodeDirectory hash type=%u size=%u",
				 hash_type, hash_size);
		return -1;
	}
	if (page_shift < 10 || page_shift > 16) {
		if (err && errlen)
			snprintf(err, errlen, "unsupported CodeDirectory page shift %u",
				 page_shift);
		return -1;
	}

	uint64_t code_limit = code_limit32;
	if (cd_version >= 0x20300u && cd_len >= 64) {
		uint64_t cl64 = get64_be(cd + 56);
		if (code_limit == 0 && cl64 != 0)
			code_limit = cl64;
	}

	if (code_limit == 0 || code_limit > (uint64_t)info.sig_dataoff) {
		if (err && errlen)
			snprintf(err, errlen,
				 "CodeDirectory codeLimit (%" PRIu64 ") exceeds signature offset (%u)",
				 code_limit, info.sig_dataoff);
		return -1;
	}

	uint64_t page_bytes = 1ULL << page_shift;
	uint64_t expected_slots = (code_limit + page_bytes - 1) / page_bytes;
	if ((uint64_t)n_code != expected_slots) {
		if (err && errlen)
			snprintf(err, errlen,
				 "CodeDirectory nCodeSlots=%u, expected %" PRIu64, n_code,
				 expected_slots);
		return -1;
	}

	if ((uint64_t)hash_off + (uint64_t)n_code * CS_HASHSIZE_SHA256 > cd_len) {
		if (err && errlen)
			snprintf(err, errlen, "CodeDirectory hash table overflows blob");
		return -1;
	}
	if (ident_off >= cd_len) {
		if (err && errlen)
			snprintf(err, errlen, "CodeDirectory identOffset %u out of bounds",
				 ident_off);
		return -1;
	}
	const char *ident_str = (const char *)(cd + ident_off);
	const void *nul = memchr(ident_str, '\0', cd_len - ident_off);
	if (!nul) {
		if (err && errlen)
			snprintf(err, errlen, "CodeDirectory identifier not NUL-terminated");
		return -1;
	}

	uint64_t exec_base = 0;
	uint64_t exec_limit = 0;
	uint64_t exec_flags = 0;
	if (cd_version >= 0x20400u && cd_len >= CS_CD_HEADER_SIZE) {
		exec_base = get64_be(cd + 64);
		exec_limit = get64_be(cd + 72);
		exec_flags = get64_be(cd + 80);
		if (info.has_text &&
		    (exec_base != info.text_fileoff || exec_limit > info.text_filesize)) {
			if (err && errlen)
				snprintf(err, errlen,
					 "CodeDirectory execSeg [%" PRIu64 ", +%" PRIu64
					 ") mismatches __TEXT [%" PRIu64 ", +%" PRIu64 ")",
					 exec_base, exec_limit, info.text_fileoff,
					 info.text_filesize);
			return -1;
		}
	}

	/* Recompute and verify every page digest. */
	const uint8_t *stored = cd + hash_off;
	uint8_t computed[SHA256_LEN];
	for (uint32_t i = 0; i < n_code; i++) {
		uint64_t off = (uint64_t)i * page_bytes;
		uint64_t rem = code_limit - off;
		size_t chunk = rem > page_bytes ? (size_t)page_bytes : (size_t)rem;
		sha256(buf + off, chunk, computed);
		if (memcmp(computed, stored + (size_t)i * CS_HASHSIZE_SHA256, CS_HASHSIZE_SHA256) !=
		    0) {
			if (err && errlen)
				snprintf(err, errlen,
					 "SHA-256 mismatch on code page %u (offset 0x%" PRIx64 ")",
					 i, off);
			return -1;
		}
	}

	if (out) {
		uint8_t cdhash[SHA256_LEN];
		sha256(cd, cd_len, cdhash);
		fprintf(out, "Identifier=%s\n", ident_str);
		fprintf(out, "CodeDirectory v=%x size=%u flags=0x%x hashes=%u+%u pageSize=%" PRIu64
			"\n",
			cd_version, cd_len, cd_flags, n_code, n_special, page_bytes);
		fprintf(out, "CodeLimit=%" PRIu64 " ExecSegBase=%" PRIu64 " ExecSegLimit=%" PRIu64
			" ExecSegFlags=0x%" PRIx64 "\n",
			code_limit, exec_base, exec_limit, exec_flags);
		fprintf(out, "CDHash=");
		for (int i = 0; i < 20; i++)
			fprintf(out, "%02x", cdhash[i]);
		fprintf(out, "\nStatus=OK\n");
	}

	return 0;
}
