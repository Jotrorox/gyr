/* libneeds.a: the unresolved-symbol listing's fixture (docs/link.md §9).
 * need_a.o wants os_malloc and os_free, need_b.o wants os_log and
 * os_malloc again, and nothing defines any of them. */
#include <stddef.h>
#include <stdint.h>

extern void *os_malloc(size_t n);
extern void os_free(void *p);
#ifdef PART_B
extern void os_log(const char *s);
extern uint32_t os_ticks;
uint32_t need_b(void)
{
	os_log("b");
	return os_malloc(4) ? os_ticks : 0;
}
#else
uint32_t need_b(void);
uint32_t need_a(void)
{
	void *p = os_malloc(8);
	os_free(p);
	return need_b();
}
#endif
