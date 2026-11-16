// mote: cparse -E
// Comments are one space (C11 5.1.1.2 phase 3), also inside directives;
// what looks like one inside a string or character is none.
#define/* here */A/* and here */1
A
int/**/x;
a /* multi
line
comment */ b
"// not a comment" c
"/* nor this */" d
'"' e // the quote is a character
f /* // nested start */ g
h // /* no comment opened
i
#if 1 /* a comment
        over lines */ + 1
two
#endif
