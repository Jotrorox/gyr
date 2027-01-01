#ifndef GYR_CABI_H
#define GYR_CABI_H

/* The C boundary between the front end, the passes and a backend
 * (docs/cabi.md): the [c] table of gyr.toml, the link of the C objects a
 * program's extern "C" functions and #[c_callback] functions need
 * (link.h), and gyr size --unsafe. */

#include "ir.h"
#include "link.h"
#include "resolve.h"

#include <stdio.h>

#define CABI_STACK_PART 2048u          /* [c] stack_bound's default on a part: 2 KB */
#define CABI_STACK_HOST (64u << 10)    /* and on a host: 64 KB (doc.pdf) */
#define CABI_MAX_STACK_ARGS 27         /* stacked argument words of one extern "C" call (Thumb) */

/* Reads [c] archives, objects, stack_bound and ram_sections of the
 * project's gyr.toml into p->c (the other keys of [c] are other
 * commands'). Errors go through diag; 0, or -1. */
int cabi_config(struct program *p);
/* Shared by native input selection and the target-independent lock. */
int cabi_section(const char *s, uint32_t n, uint8_t *os_only);
uint8_t cabi_mobile_os(const struct program *p);
int cabi_dep_shared(struct c_cfg *c, const char *dir);
/* The path of file k of p->c as the compiler opens it (the project's
 * prefix before it), into buf. */
void cabi_path(const struct program *p, uint32_t k, char *buf, size_t cap);

/* The stack a call of extern function f may use: its #[stack_bound], else
 * [c] stack_bound, else the default (docs/cabi.md §7). */
uint32_t cabi_stack_bound(const struct program *p, const struct ir_func *f);

/* Does the program of ir call C or hand C a function: is there anything
 * to link? */
int cabi_uses_c(const struct ir_program *ir);

/* The link of ir's program (docs/link.md §7): the files of [c], every
 * #[c_callback] fn of the program provided by its name, every extern
 * function ir keeps wanted, resolved. isa, sub: link_new's. NULL after an
 * error (reported), or when the program has no [c] files and calls no C;
 * *failed says which. Allocated in a. */
struct link *cabi_link(const struct ir_program *ir, arena *a, int isa, int sub, int *failed);

/* The #[c_callback] functions of p that the objects of L call by name and
 * ir does not hold as entry points yet: at most max of their declarations
 * into out. pass_reach roots them and links again until none is new. */
uint32_t cabi_wanted_callbacks(const struct ir_program *ir, const struct link *L,
			       struct decl **out, uint32_t max);

#define EXPORT_MAX 256                 /* exported functions of a program (docs/export.md §9) */

/* The names C sees (docs/export.md §1): two exports of one name, an
 * export and a #[c_callback] fn or an extern "C" declaration of one name,
 * an export named gyr_trap or as a C keyword. The errors, reported. */
int cabi_names(struct program *p);
/* Is s a keyword of C11 (or bool, true, false)? */
int cabi_c_keyword(const char *s);

/* gyr size --unsafe (docs/cabi.md §8): every extern block, every
 * callback, every pointer that crosses, every linked object with its
 * bytes. L may be NULL (nothing linked, or a target whose backend links
 * no C). */
void cabi_print_unsafe(const struct program *p, const struct ir_program *ir, const struct link *L,
		       FILE *out);
/* The lines plain gyr size adds: each linked object's bytes. */
void cabi_print_size(const struct link *L, FILE *out);
/* The line after them (docs/link.md §8.1): Gyr's bytes of flash beside
 * the C objects, those of the modules that bind them and the rest. flash
 * is the image's figure (the bar's), bytes_of the backend's attribution of
 * an image's bytes to source files (thumb_bytes_of_files). Nothing when no
 * object is linked. */
struct thumb_image;
void cabi_print_gyr(const struct program *p, const struct link *L, const struct thumb_image *img,
		     uint32_t flash, FILE *out, FILE *log);

#endif
