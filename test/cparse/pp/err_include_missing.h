// mote: cparse -E
// A header that is nowhere is an error at the directive; the rest of the
// file is still read.
// error@+1: cannot find the header "no/such/header.h"
#include "no/such/header.h"
// error@+1: cannot find the header <no_such_system_header.h>
#include <no_such_system_header.h>
// error@+1: cannot find the header <next_of_nothing.h>
#include_next <next_of_nothing.h>
still_read
