// mote: cparse -E
// Function-like macros (C11 6.10.3p10-12): arguments with parentheses and
// commas inside them, empty arguments, a name without '(' left alone.
#define ADD(a, b) ((a) + (b))
#define ID(x) x
#define NONE() nothing
#define TWO(a, b) a b
ADD(1, 2)
ADD((1, 2), f(3, 4))
ADD(ADD(1, 2), ID(3))
ID()
ID((a, b))
NONE()
NONE ()
TWO(, x)
TWO(x, )
TWO(,)
ADD
int ADD;
ID(ID)(5)
