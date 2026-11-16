// mote: cparse -E
// GNU's variadic forms vendor headers use: a named rest parameter,
// `, ## __VA_ARGS__` (the comma goes when there are no variable
// arguments), and C23's __VA_OPT__.
#define LOG(fmt, ...) printf(fmt, ## __VA_ARGS__)
#define LOGN(fmt, args...) printf(fmt, ## args)
#define OPT(fmt, ...) printf(fmt __VA_OPT__(,) __VA_ARGS__)
#define COUNT(...) n(__VA_ARGS__)
LOG("a");
LOG("a %d", 1);
LOG("a %d %d", 1, 2);
LOGN("b");
LOGN("b %d", 1);
OPT("c");
OPT("c %d", 1);
COUNT();
COUNT(1, 2, 3);
#define FIRST(a, ...) a
FIRST(1);
FIRST(1, 2, 3);
