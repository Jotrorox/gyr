// mote: cparse inc/first.h
// Several headers on the command line are one translation unit, in
// order: the second sees what the first declared and defined.
#if FROM_FIRST
struct second { struct first f; first_t b; };
#endif
