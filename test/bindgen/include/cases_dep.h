/* What cases.h names from another header: the types its declarations
 * need come with them, the rest stays out (docs/bindgen.md §3.1). */
typedef uint16_t dep_word_t;
typedef struct dep_struct { dep_word_t w; } dep_struct_t;
typedef int dep_unused_t;
void dep_unused_function(void);
#define DEP_UNUSED 1
