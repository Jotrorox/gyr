// mote: cparse -E -I inc/a -Iinc/b
// #include (C11 6.10.2): "x" beside the includer first, then the -I
// directories in order; <x> in the -I directories; a guard; a macro that
// expands to the header name.
#include "inc/twice.h"
#include "inc/twice.h"
#include <common.h>
#include <common.h>
#include "common.h"
#define HEADER "inc/twice.h"
#include HEADER
#define SYS <common.h>
#undef COMMON_H
#include SYS
#  include   "inc/twice.h"   // a comment after it
