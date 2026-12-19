#ifndef GYR_SHADER_H
#define GYR_SHADER_H

/* `shader NAME { bindings; stages }` (docs/shader.md). The parser keeps
 * the binding lines and the stage headers as SH_BIND and SH_STAGE nodes
 * and each stage's body as tokens; the type checker checks the bindings,
 * the stage headers and the handle (check.c); this file's pass hands each
 * shader, as a Header and the bodies' [Token], to std.shader's parser
 * running in the comptime interpreter, keeps the lane AST it returns on
 * the SHADER node (node->val), checks the varying contract at each draw
 * and the bindings bound before each dispatch, and hands the lane AST to
 * the shader's engine. */

#include "comptime.h"

#include <stdio.h>

#define SHADER_MAX_BINDINGS 16   /* bindings of one shader */
#define SHADER_MAX_STAGES 8      /* stages of one shader */
#define SHADER_MAX_PARAMS 8      /* inputs of one stage */
#define SHADER_MAX_TOKENS 4096   /* tokens of one shader's bodies */
#define SHADER_TEXT_MAX 40       /* bytes of a token's text a body passes on */
#define SHADER_MAX_WORKGROUP 1024
#define SHADER_SOURCE_MAX 262144 /* bytes of an engine's generated source */

/* The kind of an SH_BIND (by its word, docs/shader.md §2). */
enum sh_bind_kind { SHB_NONE, SHB_UNIFORM, SHB_STORAGE, SHB_TEXTURE, SHB_SAMPLER, SHB_PUSH };
/* The kind of an SH_STAGE. */
enum sh_stage_kind { SHS_NONE, SHS_COMPUTE, SHS_VERTEX, SHS_FRAGMENT };
int sh_bind_kind(const struct node *bind);
int sh_stage_kind(const struct node *stage);
const char *sh_stage_word(int kind);

/* A lane type as spelled in a stage header (`u32`, `simd<f32, 4>`,
 * `Position`), into buf; NULL when it is none of Lane Gyr's. */
const char *sh_type_spell(const struct node *t, char *buf, size_t n);

/* The stage of shader node x named name (interned), or NULL. */
struct node *sh_stage(const struct node *x, const char *name);
/* The binding of shader node x named name, or NULL; *index its number
 * among the bindings. */
struct node *sh_binding(const struct node *x, const char *name, uint32_t *index);

/* Does the program use shader blocks at all? */
int shader_any(const struct program *p);

/* Parses every shader of the program through std.shader (the comptime
 * interpreter's ev), checks the draws and dispatches, and lowers each
 * loaded shader on its engine; with dump, prints each shader's lane AST
 * (`gyr check --shaders`, docs/shader.md §6) to out. Called by
 * comptime_run() after the program bodies. */
struct ct_ev;
void shader_bodies(struct ct_ev *ev, struct program *p, int dump, FILE *out);

/* Atomic export of checked Metal and SPIR-V images for shader reload. */
void shader_emit(struct program *p, const char *dir);

/* Chooses the engine every shader of the program runs on (docs/shader.md
 * §11.1): "cpu_lanes", "spirv", or "" for none; and loads its module.
 * Called by the driver before the program is resolved. */
void shader_engines_load(struct program *p, const char *cli);

/* A host's GPU engine, as its manifest's GPU lists it (docs/shader.md
 * §11.1): the engine, std.gpu's backend module for it, the LIBS short names
 * that backend needs, separated by spaces. */
#define SHADER_MAX_GPU 4
struct shader_gpu {
	char name[16];
	char backend[64];
	char libs[128];
};
int shader_host_gpu(const struct module *m, struct shader_gpu *out, int max);
/* The program's shader engine ("" none) and std.gpu's backend module for
 * it ("" when the engine has none), from --shader-engine (cli), [shader]
 * engine and the host manifest's GPU; report: say what is wrong. On a host
 * the CPU-lanes engine's backend is gpu.cpu (docs/gpu.md §11). */
const char *shader_pick_engine(struct program *p, const char *cli, const char **backend, int report);
/* Does the program load std.gpu? */
int shader_uses_gpu(const struct program *p);
/* The engine shader_engines_load chose ("" none). */
const char *shader_engine(const struct program *p);
/* Did an engine make source the program does not hold yet, so that the
 * program is to be loaded again with it (docs/shader.md §13)? */
int shader_reload(const struct program *p);

/* The Gyr source the engines made for the shaders of the program, which
 * the driver adds to their modules on the second pass (docs/shader.md
 * §13): one per shader whose engine writes source. */
struct shader_source {
	const char *module;   /* the shader's module's name */
	const char *name;     /* the shader's */
	char *text;           /* malloc'd by the driver's copy */
	size_t len;
};
/* The sources of this pass: *n of them, valid until the program is freed. */
const struct shader_source *shader_sources(const struct program *p, uint32_t *n);


/* gyr size --shader NAME (docs/shader.md §15): the per-stage table, the
 * functions' bytes from size(fn name) (0: unknown). */
typedef uint32_t (*shader_fn_size)(void *ctx, const char *fn, uint32_t *instrs,
				   uint32_t *checks);
int shader_print_size(const struct program *p, const char *name, shader_fn_size size, void *ctx,
		      FILE *out);

#endif
