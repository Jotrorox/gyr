// mote: cparse -E -I inc/a
// __has_include and __has_include_next in #if, as GCC has them.
#if __has_include("inc/once.h")
quoted_found
#endif
#if __has_include(<common.h>) && !__has_include(<no_such.h>)
angle_found
#endif
#if __has_include(<stdint.h>) && __has_include(<stddef.h>)
bundled_found
#endif
#if defined(__has_include) || !__has_include("nothing.h")
not_found
#endif
#ifdef __has_include
#error __has_include is no macro here
#endif
