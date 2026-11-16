// mote: cparse
// Declaring something again the same way is allowed (C11 6.7p3-4,
// 6.2.7) and recorded once.
typedef unsigned int uint;
typedef unsigned int uint;
typedef unsigned uint;
int f(int a);
int f(int b);
extern int f(int);
int g();
int g(int, char);
extern int v;
extern int v;
extern int arr[];
extern int arr[4];
struct s;
struct s;
struct s { int a; };
struct s;
enum e { E_A };
enum e;
static inline int h(void) { return 1; }
int h(void);
