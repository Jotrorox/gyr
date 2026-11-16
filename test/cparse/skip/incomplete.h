// mote: cparse
// A member of an incomplete type has no layout, so the struct that holds
// it has none; a pointer to an incomplete type is as good as any.
struct opaque;
struct by_pointer { struct opaque *p; int n; };
struct by_value { struct opaque o; int n; };
struct uses_failed { struct by_value v; };
union by_value_u { struct opaque o; char c; };
struct self_by_value { struct self_by_value inner; };
struct incomplete_array_inside { int a[]; int b; };
struct function_member { int f(void); };
struct void_member { void v; };
extern struct opaque extern_is_fine;
struct opaque returns_it(void);
void takes_pointer(struct opaque *);
enum forward_enum;
struct with_forward_enum { enum forward_enum e; };
struct bitfield_of_struct { struct by_pointer b : 3; };
struct bitfield_too_wide { int a : 33; };
struct bitfield_negative { int a : -1; };
struct bitfield_named_zero { int a : 0; };
struct bitfield_float { float f : 3; };
struct storage_inside { static int s; };
enum empty_enum { };
enum bad_enum { BAD = 1.5 };
enum reuses_value { REUSED = sizeof(struct opaque) };
int after;
