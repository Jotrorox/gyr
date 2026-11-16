// mote: cparse -E -I inc/a -I inc/b
// #include_next (GNU): the search goes on after the directory the
// including file was found in. ESP-IDF's wrappers of newlib's headers
// are written with it.
#include <next.h>
