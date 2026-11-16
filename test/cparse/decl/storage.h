// mote: cparse
// Objects (C11 6.7, 6.9.2): storage classes and initializers, which are
// passed over, braces and strings and commas inside them too.
extern int e;
static int s;
int tentative;
static const int limit = 100;
const char *const version = "1.2.3; not a terminator, nor } this";
static const int table[] = { 1, 2, 3, (4, 5), [6] = 7 };
static const struct { int a; char b; } pair = { .a = 1, .b = ';' };
int multi = 1, more = 2, *ptr = &multi, arr[2] = { 0, 1 };
_Thread_local int tls;
static __thread int tls2;
extern _Thread_local int tls3;
static void (*const hook)(void) = (void (*)(void))0;
static const char braces[] = "{{{";
static const char quote = '"', brace = '{';
