/* mote prof --gpu: the frame lines std.gpu writes in an image built with
 * hal.host.prof_gpu() true, read back into the frame rate and the GPU time
 * of each stage, and the frame log (docs/gpu.md §7).
 *
 *     mote: prof gpu stage MARK NAME
 *     mote: prof gpu frame N cpu NS gpu K MARK:NS ...
 *
 * A frame line is written when a frame's fence has passed: N the frames
 * recorded so far, NS the host's monotonic clock then, and the frame's K
 * timestamps (the first is its start, 0) as MARK:NS from its start, each
 * after the commands its mark names. A stage's time is its timestamp less
 * the one before it. */

#include "prof.h"
#include "arena.h"
#include "diag.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GPU_MARKS 256
#define GPU_NAME_MAX 64
#define GPU_FRAMES_MAX (1u << 20)   /* frames of one run: over three hours at 120 Hz */

struct gpu_frame {
	uint64_t n, cpu, total;
	uint32_t first;   /* its stage times in times[first .. first + count] */
	uint16_t count;
};

struct gpu_time {
	uint8_t mark;
	uint64_t ns;
};

struct gpu_prof {
	arena a;   /* every table, doubled in it as it grows; freed with the report */
	char names[GPU_MARKS][GPU_NAME_MAX];
	struct gpu_frame *frames;
	uint32_t nframes, cap;
	struct gpu_time *times;
	uint32_t ntimes, tcap;
	uint8_t seen[GPU_MARKS];
};

static void grow(arena *a, void **p, uint32_t *cap, uint32_t want, size_t elem)
{
	if (want <= *cap)
		return;
	uint32_t c = *cap ? *cap * 2 : 1024;
	while (c < want)
		c *= 2;
	void *q = arena_alloc(a, (size_t)c * elem);
	if (*cap)
		memcpy(q, *p, (size_t)*cap * elem);
	*p = q;
	*cap = c;
}

static int read_u64(const char **s, const char *e, uint64_t *v)
{
	const char *p = *s;
	while (p < e && *p == ' ')
		p++;
	if (p >= e || *p < '0' || *p > '9')
		return -1;
	uint64_t x = 0;
	while (p < e && *p >= '0' && *p <= '9')
		x = x * 10 + (uint64_t)(*p++ - '0');
	*v = x;
	*s = p;
	return 0;
}

static int word(const char **s, const char *e, const char *w)
{
	const char *p = *s;
	while (p < e && *p == ' ')
		p++;
	size_t n = strlen(w);
	if ((size_t)(e - p) < n || memcmp(p, w, n) != 0)
		return -1;
	*s = p + n;
	return 0;
}

static int frame_line(struct gpu_prof *G, const char *s, const char *e, uint32_t lineno)
{
	uint64_t n, cpu, k;
	if (read_u64(&s, e, &n) || word(&s, e, "cpu") || read_u64(&s, e, &cpu) || word(&s, e, "gpu") ||
	    read_u64(&s, e, &k)) {
		error_plain("prof --gpu: line %u: a frame line is 'frame N cpu NS gpu K MARK:NS…' "
			    "(docs/gpu.md §7)", lineno);
		return -1;
	}
	if (G->nframes >= GPU_FRAMES_MAX) {
		error_plain("prof --gpu: more than GPU_FRAMES_MAX = %u frames", GPU_FRAMES_MAX);
		return -1;
	}
	grow(&G->a, (void **)&G->frames, &G->cap, G->nframes + 1, sizeof *G->frames);
	struct gpu_frame *f = &G->frames[G->nframes++];
	f->n = n;
	f->cpu = cpu;
	f->total = 0;
	f->first = G->ntimes;
	f->count = 0;
	uint64_t prev = 0;
	while (s < e) {
		uint64_t mark, ns;
		if (read_u64(&s, e, &mark) || s >= e || *s++ != ':' || read_u64(&s, e, &ns) ||
		    mark >= GPU_MARKS) {
			error_plain("prof --gpu: line %u: a timestamp is MARK:NS, MARK below %d", lineno,
				    GPU_MARKS);
			return -1;
		}
		grow(&G->a, (void **)&G->times, &G->tcap, G->ntimes + 1, sizeof *G->times);
		G->times[G->ntimes++] = (struct gpu_time){(uint8_t)mark, ns >= prev ? ns - prev : 0};
		G->seen[mark] = 1;
		f->count++;
		prev = ns;
		f->total = ns;
		while (s < e && *s == ' ')
			s++;
	}
	return 0;
}

static int read_text(struct gpu_prof *G, const char *text, size_t len)
{
	uint32_t lineno = 0;
	for (size_t at = 0; at < len;) {
		const char *s = text + at, *nl = memchr(s, '\n', len - at);
		const char *e = nl ? nl : text + len;
		at = (size_t)(e - text) + 1;
		lineno++;
		if ((size_t)(e - s) < 15 || memcmp(s, "mote: prof gpu ", 15) != 0)
			continue;
		s += 15;
		if (!word(&s, e, "stage")) {
			uint64_t m;
			if (read_u64(&s, e, &m) || m >= GPU_MARKS || s >= e || *s != ' ') {
				error_plain("prof --gpu: line %u: a stage line is 'stage MARK NAME'", lineno);
				return -1;
			}
			s++;
			snprintf(G->names[m], GPU_NAME_MAX, "%.*s", (int)(e - s), s);
		} else if (!word(&s, e, "frame")) {
			if (frame_line(G, s, e, lineno))
				return -1;
		}
	}
	return 0;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

/* mean, p50, p99 and max of v[0..n) (sorted here), in ms */
static void stats(uint64_t *v, uint32_t n, double out[4])
{
	memset(out, 0, 4 * sizeof out[0]);
	if (!n)
		return;
	qsort(v, n, sizeof *v, cmp_u64);
	double sum = 0;
	for (uint32_t i = 0; i < n; i++)
		sum += (double)v[i];
	out[0] = sum / n / 1e6;
	out[1] = (double)v[n / 2] / 1e6;
	out[2] = (double)v[(uint64_t)(n - 1) * 99 / 100] / 1e6;
	out[3] = (double)v[n - 1] / 1e6;
}

static const char *mark_name(const struct gpu_prof *G, uint32_t m, char *buf, size_t n)
{
	if (G->names[m][0])
		return G->names[m];
	snprintf(buf, n, m == 0xFF ? "render pass" : "mark %u", m);
	return buf;
}

int prof_gpu_report(const char *label, const char *text, size_t len, FILE *log, double *fps_out)
{
	arena a = {0};
	struct gpu_prof *G = arena_alloc(&a, sizeof *G);
	memset(G, 0, sizeof *G);
	G->a = a;
	int rc = read_text(G, text, len);
	if (rc == 0 && G->nframes < 2) {
		error_plain("prof --gpu: the run wrote %u frame line%s: std.gpu writes one per frame of "
			    "an image built by mote prof --gpu, after each present or submit (docs/gpu.md §7)",
			    G->nframes, G->nframes == 1 ? "" : "s");
		rc = -1;
	}
	if (rc == 0) {
		uint32_t nf = G->nframes;
		uint64_t *v = arena_alloc(&G->a, (size_t)nf * sizeof *v);
		double secs = (double)(G->frames[nf - 1].cpu - G->frames[0].cpu) / 1e9;
		double fps = secs > 0 ? (nf - 1) / secs : 0;
		if (fps_out)
			*fps_out = fps;
		double st[4];
		uint32_t slow = 0;
		for (uint32_t i = 1; i < nf; i++) {
			v[i - 1] = G->frames[i].cpu - G->frames[i - 1].cpu;
			if (v[i - 1] > 1000000000u / 60 + 1000000u)   /* over 1/60 s by a millisecond */
				slow++;
		}
		stats(v, nf - 1, st);
		printf("gpu profile of %s: %u frames in %.2f s\n", label, nf, secs);
		printf("frame rate: %.1f fps; frame interval mean %.2f ms, p50 %.2f, p99 %.2f, max %.2f "
		       "(%u over 1/60 s by more than 1 ms)\n", fps, st[0], st[1], st[2], st[3], slow);
		for (uint32_t i = 0; i < nf; i++)
			v[i] = G->frames[i].total;
		stats(v, nf, st);
		printf("gpu time a frame: mean %.3f ms, p50 %.3f, p99 %.3f, max %.3f\n", st[0], st[1], st[2],
		       st[3]);
		printf("  %-28s %9s %9s %9s %9s %6s\n", "stage", "mean ms", "p50", "p99", "max", "share");
		double all = 0;
		for (uint32_t t = 0; t < G->ntimes; t++)
			all += (double)G->times[t].ns;
		for (uint32_t m = 1; m < GPU_MARKS; m++) {
			if (!G->seen[m])
				continue;
			uint32_t k = 0;
			double sum = 0;
			for (uint32_t i = 0; i < nf; i++) {
				const struct gpu_frame *f = &G->frames[i];
				uint64_t s = 0;
				int any = 0;
				for (uint32_t j = 0; j < f->count; j++)
					if (G->times[f->first + j].mark == m) {
						s += G->times[f->first + j].ns;
						any = 1;
					}
				if (any) {
					v[k++] = s;
					sum += (double)s;
				}
			}
			stats(v, k, st);
			char buf[32];
			printf("  %-28s %9.3f %9.3f %9.3f %9.3f %5.1f%%\n", mark_name(G, m, buf, sizeof buf), st[0],
			       st[1], st[2], st[3], all > 0 ? 100.0 * sum / all : 0.0);
		}
		if (log) {
			fflush(stdout);   /* the report before the log, when both go to one place */
			fprintf(log, "# mote prof --gpu: %s, %u frames in %.2f s, %.1f fps (docs/gpu.md §7)\n",
				label, nf, secs, fps);
			fprintf(log, "# frame  t_ms  interval_ms  gpu_ms  then each stage as NAME=ms\n");
			for (uint32_t i = 0; i < nf; i++) {
				const struct gpu_frame *f = &G->frames[i];
				double t = (double)(f->cpu - G->frames[0].cpu) / 1e6;
				double dt = i ? (double)(f->cpu - G->frames[i - 1].cpu) / 1e6 : 0.0;
				fprintf(log, "%llu %.3f %.3f %.3f", (unsigned long long)f->n, t, dt,
					(double)f->total / 1e6);
				for (uint32_t j = 0; j < f->count; j++) {
					const struct gpu_time *g = &G->times[f->first + j];
					char buf[32];
					fprintf(log, " %s=%.3f", mark_name(G, g->mark, buf, sizeof buf),
						(double)g->ns / 1e6);
				}
				fputc('\n', log);
			}
		}
	}
	a = G->a;
	arena_free(&a);
	return rc;
}
