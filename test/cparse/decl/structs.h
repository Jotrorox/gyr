// mote: cparse
// Structures (C11 6.7.2.1): forward declarations, pointers to itself,
// nesting, anonymous structs and unions as members (6.7.2.1p13), tags
// declared inside other declarations.
struct forward;
struct point { int x, y; };
struct rect { struct point min, max; };
struct list { struct list *next, *prev; void *item; };
struct tree { struct tree *left; struct tree *right; struct point at; };
struct uses_forward { struct forward *f; };
struct forward { char c; };
struct outer {
	int kind;
	struct inner { short a; short b; } in;
	struct { int anon_x; int anon_y; };
	union { int as_int; float as_float; };
	struct inner again;
};
struct with_arrays { char name[16]; int values[4]; struct point pts[2]; };
typedef struct { int a; } anon_t;
typedef struct tagged { int a; } tagged_t, *tagged_ref;
struct empty_gnu { };
struct holder { struct declared_inside { int v; } *ptr; };
extern struct declared_inside inside;
struct point origin(void);
