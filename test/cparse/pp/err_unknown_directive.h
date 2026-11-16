// mote: cparse -E
// error@+1: unknown directive #frobnicate
#frobnicate 1 2 3
// error@+1: expected a directive name after '#'
# "string"
// error@+1: unknown directive #import
#import <x.h>
after
