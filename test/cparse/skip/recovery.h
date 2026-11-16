// mote: cparse
// After a declaration that is skipped the next one is read: past a
// struct's braces, an initializer's, a function's body.
struct bad_member { __int128 x; int y; } trailing_declarator;
int after_struct;
enum bad_enum { A = 1, B = unknown_name, C } trailing_enum;
int after_enum;
__int128 with_init = { 1, 2, { 3 } };
int after_init;
__int128 function_with_body(void) { if (1) { return 0; } return 1; }
int after_body;
static inline __int128 inline_with_body(int a) { return a; }
int after_inline;
typedef struct { _Complex double z; } bad_typedef_t;
int after_typedef;
bad_typedef_t uses_the_missing_typedef;
int after_use;
int good, __int128 bad_second;
int after_list;
struct ok { int a; } ok_one, __int128 not_ok;
int last;
