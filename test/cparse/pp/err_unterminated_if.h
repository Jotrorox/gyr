// mote: cparse -E
// A group left open at the end of its file.
#if 1
one
// error@+1: this #if has no #endif
#ifdef X
// error@-4: this #if has no #endif
