// mote: cparse
// typedef (C11 6.7.8): of typedefs, of pointers and arrays, several
// declarators in one, and the same typedef twice, which C11 allows.
typedef int word;
typedef word *word_ptr, word_pair[2], (*word_fn)(word);
typedef word_ptr *word_ptr_ptr;
typedef const word cword;
typedef cword *cword_ptr;
typedef word word;
typedef word_pair pairs[3];
typedef struct node node_t;
typedef node_t *node_ref;
struct node { node_ref next; word value; };
typedef int (binary)(int, int);
typedef binary *binary_ptr;
extern word_pair g_pair;
extern pairs g_pairs;
binary add;
