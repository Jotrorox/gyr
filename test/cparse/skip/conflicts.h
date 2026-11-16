// mote: cparse
// A name declared twice in ways that do not agree: the first stands, the
// second is skipped.
struct s { int a; };
struct s { int b; };
union s;
enum s { S_A };
typedef int t;
typedef long t;
int f(int);
int f(long);
char f(int);
extern int v;
extern long v;
int t;
enum e1 { DUP };
enum e2 { DUP, OTHER };
typedef int f;
enum e3 { E3 };
enum e3 { E3_AGAIN };
struct nested_twice { struct nested_twice { int x; } y; };
int still_read;
