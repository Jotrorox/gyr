// mote: cparse
// An array's size has to be a constant the parser can value.
extern int n;
extern int by_variable[n];
void star(int rows, int a[*]);
extern int by_call[size()];
extern int negative[-1];
extern int by_float[2.5];
extern int divided[4 / 0];
extern int huge[0x7fffffff][0x7fffffff];
extern int fine[4];
void vla_param(int rows, int cols, int m[rows][cols]);
struct has_vla { int n; int data[n]; };
extern void void_array[4];
extern int fn_array[4](void);
int returns_array(void)[4];
int returns_function(void)(void);
int after;
