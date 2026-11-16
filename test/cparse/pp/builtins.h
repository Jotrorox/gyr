// mote: cparse -E
// The GCC built-ins vendor headers use outside function bodies are
// predefined as macros that do nothing (docs/cparse.md §2.7).
__builtin_expect(x == 1, 0)
__builtin_constant_p(x)
__builtin_types_compatible_p(int, long)
__builtin_unreachable()
__builtin_choose_expr(1, a, b)
#if __has_attribute(packed) || __has_builtin(__builtin_clz) || __has_feature(x) || __has_extension(y)
#error these are all 0
#endif
#if __has_c_attribute(nodiscard) || __has_cpp_attribute(nodiscard) || __has_warning("-Wall")
#error and so are these
#endif
__builtin_clz(x)
