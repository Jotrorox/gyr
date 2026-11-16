/* Included by the basic_* cases: one header, each target's layout. */
struct scalars {
	char c; short s; char c2; int i; char c3; long l; char c4; long long ll;
	char c5; float f; char c6; double d; char c7; void *p; char c8;
};
struct has_long_double { char c; long double ld; char d; };
struct padding_tail { int i; char c; };
struct padding_none { char a; char b; short s; int i; };
struct nested { char tag; struct padding_tail inner; char end; };
struct arrays { char a[3]; short s[3]; char b; long long ll[2]; };
struct pointers { char c; char *p; char d; void (*fn)(void); };
struct llong_first { long long ll; char c; };
struct double_in_middle { char a; double d; char b; };
union mixed { char c; int i; long long ll; char bytes[9]; };
enum small { SMALL_A, SMALL_B };
enum medium { MEDIUM_A, MEDIUM_B = 300 };
enum large { LARGE_A, LARGE_B = 70000 };
enum negative { NEG_A = -1, NEG_B = 1 };
enum huge { HUGE_A = 0x100000000 };
struct enums { char c; enum small s; enum medium m; enum large l; enum negative n; };
struct bools { _Bool a; _Bool b; int i; _Bool c; };
typedef struct { short s; char c; } odd_t;
struct of_odd { odd_t a[3]; char c; };
typedef int vector_t[5];
struct with_vector { char c; vector_t v; };
