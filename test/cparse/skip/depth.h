// mote: cparse
// Nesting has a limit, CPARSE_MAX_DEPTH: passing it is an error that
// names it, and the declaration is skipped like any other.
// error@+1: declaration nested deeper than CPARSE_MAX_DEPTH = 64
int ((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((deep))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))));
// error@+1: declaration nested deeper than CPARSE_MAX_DEPTH = 64
extern int sized[((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((1))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))];
// error@+1: declaration nested deeper than CPARSE_MAX_DEPTH = 64
struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { struct { int x; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m; } m;
int **********************************************************************many_stars;
int many_dims[2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2][2];
int fine;
