/* Assignments (docs/link.md §11): crc32_update is the "ROM's", so the
 * member that defines it is not pulled in; crc_seed is crc32.o's own,
 * and the assignment wins over it, as in ld's scripts. */
crc32_update = 0x40001234;
// a C++ comment: Espressif's scripts go through cpp
crc_seed = 0x3fcdf000 ;
nobody_wants_me = 16;
