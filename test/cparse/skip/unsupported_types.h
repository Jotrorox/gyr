// mote: cparse
// Types the parser does not have: each declaration is skipped with the
// reason, and the declarations around it are read.
int before;
__int128 i128;
unsigned __int128 u128;
_Complex double cd;
double _Complex dc;
__typeof__(before) same_as_before;
typeof(int) plain_typeof;
_Float16 half;
__float128 quad;
_Atomic(int) atomic_spec;
void (^block)(void);
typedef int si_int __attribute__((mode(SI)));
typedef float v4 __attribute__((vector_size(16)));
int long long long too_long;
unsigned float what;
short char sc;
signed unsigned su;
void value_of_void;
int after;
