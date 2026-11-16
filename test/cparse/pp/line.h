// mote: cparse -E
// #line, #ident, GCC's line markers and the null directive are accepted
// and do nothing (docs/cparse.md §2.6): __LINE__ stays the file's.
#line 100
__LINE__
#line 200 "other.c"
__FILE__ __LINE__
# 300 "marker.c" 1
#ident "version"
#
#   /* a null directive with a comment */
__LINE__
