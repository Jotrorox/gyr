// mote: cparse
// Functions with a body are recorded as present and not translated;
// whatever the body holds is passed over to its closing brace.
static inline int add(int a, int b) { return a + b; }
static inline __attribute__((always_inline)) int twice(int a)
{
	if (a) { a *= 2; } else { a = 0; }
	return a;
}
inline int plain_inline(void) { return 1; }
static int not_inline(int x) { return x; }
int external_definition(void) { return 0; }
static inline const char *text(void) { return "a } in a string and a ' quote"; }
static inline char brace(void) { return '}'; }
static inline void nested(void)
{
	struct local { int a; } l = { 1 };
	for (int i = 0; i < 3; i++) { do { l.a++; } while (0); }
	(void)l;
}
static __inline__ unsigned long long wide(unsigned a) { return (unsigned long long)a << 32; }
__extension__ static __inline int gnu_inline(void) { return ({ int v = 1; v; }); }
int add(int a, int b);
int declared_after(void);
int after_all;
