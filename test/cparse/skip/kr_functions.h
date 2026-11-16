// mote: cparse
// Old-style definitions and identifier lists (C11 6.9.1p13, an
// obsolescent feature) are skipped; a declaration without a prototype
// is read.
int old_style(a, b)
	int a;
	char b;
{
	return a + b;
}
int identifier_list(a, b);
int no_prototype();
int implicit_int_return(void);
implicit(void);
int after;
