// mote: cparse -E
// error@+1: #include needs "FILE" or <FILE>
#include
// error@+1: #include needs "FILE" or <FILE>
#include 42
// error@+1: #include needs "FILE" or <FILE>
#include "unterminated
// error@+1: #include needs "FILE" or <FILE>
#include <unterminated
// error@+1: #include needs "FILE" or <FILE>
#include NOT_A_MACRO
// error@+1: #include needs "FILE" or <FILE>
#include ""
after
