// mote: cparse -E
// #error is an error with the line's text; #warning a warning; neither
// counts in a skipped group.
// error@+1: #error unsupported configuration : 42
#error unsupported configuration: 42
#warning this is only a warning
#if 0
#error not reached
#warning not reached
#endif
// error@+1: #error
#error
after
