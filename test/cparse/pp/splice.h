// mote: cparse -E
// A backslash before a newline joins the lines (C11 5.1.1.2 phase 2),
// anywhere: in a directive, inside a token, in a // comment. The last
// lines of this file end in CR LF.
#define LONG first \
  second \
  third
LONG
int spl\
iced = 1\
2;
#def\
ine X 5
X
// a comment that goes on \
   this_is_still_comment
"str\
ing"
#define CR one \
  two
CR
