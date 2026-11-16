// mote: cparse
// Enumerations (C11 6.7.2.2): values that count on, constant
// expressions, an enumerator written with an earlier one, negative and
// large values, a trailing comma.
enum color { RED, GREEN, BLUE };
enum flags { F_NONE = 0, F_A = 1 << 0, F_B = 1 << 1, F_C = 1 << 2, F_ALL = F_A | F_B | F_C };
enum gaps { G_FIRST = 10, G_NEXT, G_JUMP = 20, G_AFTER, G_SAME = G_NEXT, };
enum negative { N_MIN = -2, N_MINUS_ONE, N_ZERO, N_ONE };
enum big { B_MAX = 0x7fffffff };
enum unsigned_big { U_MAX = 0xffffffff };
enum sized { S_A = sizeof(int), S_B = sizeof(char) + 1, S_C = (S_A > S_B) ? 100 : 200 };
enum chars { C_A = 'A', C_NL = '\n' };
enum { ANON_A, ANON_B = 5 };
typedef enum { T_OFF, T_ON } toggle_t;
typedef enum state { ST_IDLE, ST_RUN, ST_DONE = ST_RUN + 5 } state_t;
enum forward_use;
struct with_enum { enum color c; toggle_t t; enum state s; };
extern enum color current;
enum color next_color(enum color c);
extern int by_color[BLUE + 1];
