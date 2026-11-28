#ifndef MOTE_PROF_H
#define MOTE_PROF_H

/* mote prof, the sampling profiler (Phase 4, task 84; docs/prof.md).
 *
 * The profiling image's runtime is the host backends' (src/a64_prof.c,
 * src/x64_prof.c, HOST_OPT_PROF); it writes the lines of docs/prof.md §3
 * to fd 2 when the run ends. This module reads those lines, attributes
 * each sample to a source function, a task and a thread, and prints the
 * table or the folded stacks (§4). */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The image's buffer and records (docs/prof.md §2.1, §9). */
#define PROF_SAMPLES 262144u
#define PROF_RECORD 256u
#define PROF_DEPTH 27u
#define PROF_FRAME_GAP (16u << 20)   /* the most from one frame record to the next */
#define PROF_RATE_MIN 100u
#define PROF_RATE_MAX 4000u
#define PROF_RATE_DEFAULT 1000u
#define PROF_RATE_DEFAULT_WIN 500u  /* Windows: a sample suspends a thread, ~30 us in a VM (docs/windows.md §4.7) */
#define PROF_LINE_MAX 1024u
#define PROF_STDERR_MAX (512u << 20)
#define PROF_TOP 25u
#define PROF_FUNCS_MAX 65536u
#define PROF_THREADS_MAX 64u   /* threads numbered apart (macOS), the rest share the last number */
#define PROF_EXIT_REFUSED 125   /* the image's status when no source could be armed */

/* The control block __mote_prof (docs/prof.md §2.1). */
#define PROF_CB_BUF 0u
#define PROF_CB_CAP 8u
#define PROF_CB_NEXT 16u
#define PROF_CB_STOP 24u
#define PROF_CB_MAIN 32u
#define PROF_CB_EVENT 40u
#define PROF_CB_DUMPED 48u
#define PROF_CB_SIZE 64u
#define PROF_OUT_SIZE 4096u
#define PROF_OUT_FLUSH 4000u

/* A record's fields (docs/prof.md §2.1). */
#define PROF_R_PC 0u
#define PROF_R_LR 8u
#define PROF_R_TID 16u
#define PROF_R_TASK 24u
#define PROF_R_TAG 32u
#define PROF_R_FRAMES 40u

/* program.prof_source and the header's SOURCE. */
enum { PROF_SRC_TIMER = 0, PROF_SRC_PERF = 1 };
/* program.prof_event: what --event asked for. */
enum { PROF_EV_ANY = 0, PROF_EV_CYCLES = 1, PROF_EV_CLOCK = 2 };
/* The header's EVENT: the perf event that opened (§2.3), or the timer. */
enum { PROF_GOT_CYCLES = 0, PROF_GOT_CYCLES_USER = 1, PROF_GOT_CLOCK = 2,
       PROF_GOT_CLOCK_USER = 3, PROF_GOT_ITIMER = 4,
       PROF_GOT_THREAD = 5 /* Windows: a timer thread suspends and reads each thread (docs/windows.md §4.7) */ };

struct program;
struct a64_image;
struct ir_program;

/* What mote prof prints (docs/prof.md §1). */
struct prof_opts {
	const char *label;      /* the program as the header names it */
	int flame;              /* the folded stacks in place of the table */
	FILE *flame_out;        /* with -o: the folded stacks go here, the table to stdout */
	int verbose;            /* every row */
};

/* Attributes the sample lines in text (the image's stderr, or a --samples
 * file) against the image img built from p (its IR ir) and prints the
 * table or the folded stacks to stdout (docs/prof.md §4). Lines that are
 * not the profiler's are ignored. Returns the number of samples, or -1
 * after an error (reported). */
long prof_report(const struct prof_opts *po, const struct program *p, const struct ir_program *ir,
		 const struct a64_image *img, const char *text, size_t len);

/* The name of a Linux errno a profiling image reported (§2.3). */
const char *prof_errno_name(unsigned long e);

/* Is the line (n bytes, no newline) one of the profiler's (§3)? */
int prof_is_line(const char *line, size_t n);

/* mote prof --gpu (docs/gpu.md §7): the run's `mote: prof gpu` lines read
 * back; the frame rate and each stage's GPU time printed, and with log
 * the frame log written. The frame rate into *fps when fps is given. 0, or
 * -1 after an error. */
int prof_gpu_report(const char *label, const char *text, size_t len, FILE *log, double *fps);

#endif
