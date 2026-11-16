// mote: cparse
// Function pointers in every position a vendor header puts them.
typedef void (*callback_t)(void *arg);
typedef int (*compare_t)(const void *, const void *);
typedef void (*handler_t)(int event, void *data, unsigned len);
typedef callback_t (*factory_t)(int kind);
extern void (*on_event)(int);
extern void (*handlers[8])(int);
extern void (*(*table)[4])(void);
void set_callback(callback_t cb, void *arg);
void set_raw(void (*cb)(int, char), int n);
/* a function returning a pointer to a function: signal() */
void (*signal(int sig, void (*func)(int)))(int);
/* a function returning a pointer to an array */
int (*rows(void))[3];
/* a pointer to a function returning a pointer to a function */
extern int (*(*pick)(int))(double);
struct driver {
	int (*open)(const char *path);
	int (*read)(void *buf, unsigned len);
	void (*close)(void);
	handler_t on_data;
};
typedef int (*varargs_t)(const char *, ...);
void qsort_like(void *base, unsigned n, unsigned size, int (*cmp)(const void *, const void *));
