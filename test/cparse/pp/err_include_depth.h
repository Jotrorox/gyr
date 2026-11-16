// mote: cparse -E
// A file that includes itself: the nesting limit is an error that names
// it, and the run ends there.
depth
// error@+1: #include nested deeper than CPP_MAX_INCLUDE_DEPTH = 64
#include "err_include_depth.h"
