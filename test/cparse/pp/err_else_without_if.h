// mote: cparse -E
// error@+1: #endif without #if
#endif
// error@+1: #else without #if
#else
// error@+1: #elif without #if
#elif 1
#if 1
#else
// error@+1: #else after #else
#else
// error@+1: #elif after #else
#elif 1
// error@+1: #elifdef after #else
#elifdef X
#endif
// error@+1: #ifdef needs a macro name
#ifdef
#endif
// error@+1: #ifndef needs a macro name
#ifndef 3
#endif
#if 0
// error@+1: #elifdef needs a macro name
#elifdef
#endif
// error@+1: #undef needs a macro name
#undef
done
