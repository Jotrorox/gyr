// mote: cparse -E
// #undef and redefinition: the definition in force where the name is used.
#define V 1
V
#undef V
V
#define V 2
V
#define V 3
V
#undef NEVER_DEFINED
#define F(x) x
F(1)
#undef F
F(1)
#define F 7
F(1)
