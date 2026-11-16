// mote: cparse -E -D 1BAD=2
// A -D that is no macro definition is reported at the line made of it.
// error@1: #define needs a macro name
x
