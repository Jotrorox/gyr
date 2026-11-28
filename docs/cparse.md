# The bundled C preprocessor and declaration parser

Phase 3, task 51. The spec of `src/cpp.c` (the preprocessor),
`src/cparse.c` (the declaration parser, the C ABIs and the layouts),
`src/cparse_dump.c` (the dump), `src/cparse_hdrs.c` (the bundled headers)
and `src/cparse_cmd.c` (`mote cparse`, `[c] headers`), with their one
interface, `src/cparse.h`.

Mote calls vendor code through its headers: the radio stacks of the
ESP32-C3, the pico-sdk's drivers. Reading those headers needs a C
preprocessor and enough of a C parser to know every declaration, and
needs neither a C compiler nor an SDK installed. This pass is that: it
reads headers and produces a table of declarations with their layouts on
the target's C ABI. It compiles nothing; a function body is passed over.
`extern "C"` (task 52) and `mote bindgen` (task 54) read the table.

Two rules shape it:

- **Nothing a header does is fatal to the parser.** A declaration it does
  not understand is skipped to its end and listed with its file, line and
  the reason (§6). The preprocessor is stricter, because a wrong guess
  there changes every declaration after it: a header that cannot be
  found, a malformed directive, `#error` and a limit are errors (§2.8).
- **Everything is bounded** (§8): include depth, macro expansion, token
  count, nesting. Passing a limit is an error that names it.

## 1. The pass

```
headers ──cpp.c──▶ tokens ──cparse.c──▶ struct cparse (declarations, constants, skipped)
```

`cparse_run()` preprocesses the headers named, in order, as one
translation unit, into one array of tokens (at most `CPP_MAX_TOKENS`),
parses the array, and then looks at every macro still defined for a
constant (§5). Memory is the table's arena and string table; the
preprocessor's second arena holds the expansion in progress and is
rewound between top-level tokens.

Diagnostics go through `diag.h`: every file read is registered there, so
an error shows its line. A token made by a macro has the position of the
macro's invocation in a file, which is where a declaration "is".

## 2. The preprocessor

Translation phases 1 to 4 of C11 5.1.1.2.

### 2.1 Lines and tokens

A backslash before a newline (LF or CR LF) joins the lines, anywhere,
inside a token too. A comment is one space. The pp-tokens are those of
C11 6.4: identifiers (`$` and bytes above 0x7f are letters), pp-numbers,
character constants and string literals with their prefixes (`L`, `u`,
`U`, `u8`), punctuators, and "other": a byte that starts no token, or a
literal the line ends in. Not supported, and never met in the headers
this is for: trigraphs, digraphs, universal character names in
identifiers.

### 2.2 Directives

`#define`, `#undef`, `#include`, `#include_next`, `#if`, `#ifdef`,
`#ifndef`, `#elif`, `#elifdef`, `#elifndef` (C23), `#else`, `#endif`,
`#error`, `#warning`, `#pragma`. `#line`, `#ident`, GCC's `# 33 "file"`
markers and the null directive are accepted and do nothing: `__LINE__`
and the positions of diagnostics stay the file's (§2.6). Any other name
is an error.

In a skipped group only the directives that open and close groups are
looked at (C11 6.10.1p6): nothing else there is an error.

A directive inside the arguments of a macro invocation is carried out
(C11 6.10.3p11 leaves it undefined; GCC does the same).

### 2.3 Macros

Object-like and function-like macros as C11 6.10.3 has them, with what
vendor headers use beyond it:

- `#` makes a string of its argument's spelling: one space where the
  tokens had white space between them, `"` and `\` escaped inside string
  literals and character constants (6.10.3.2).
- `##` joins two tokens when their spellings make one token; an empty
  argument is a placemarker. Spellings that make no single token stay
  two tokens, without an error (GCC's is an error; headers that do it
  are not rejected for a macro they may never use).
- A parameter not next to `#` or `##` is replaced by its argument fully
  expanded (6.10.3.1). The result is rescanned with the rest of the file
  (6.10.3.4): a function-like macro's name at the end of a replacement
  takes its arguments from what follows. A macro is not replaced inside
  its own expansion, and a name left unreplaced that way stays so.
- `...` and `__VA_ARGS__` (6.10.3p12); GNU's named rest parameter
  (`args...`); GNU's `, ## __VA_ARGS__`, which drops the comma when there
  are no variable arguments and does not paste when there are; C23's
  `__VA_OPT__( )`.
- A redefinition replaces the definition without a diagnostic, whatever
  the new replacement list is.

The numbers of arguments must agree (6.10.3p4); `F()` is one empty
argument for a macro of one parameter.

### 2.4 `#if`

The line has its `defined NAME`, `defined(NAME)`, `__has_include("f")`,
`__has_include(<f>)` and `__has_include_next(...)` valued first, is then
macro-expanded, and is evaluated as C11 6.10.1p4 says: every remaining
identifier is 0; arithmetic is in `intmax_t` and `uintmax_t` (64 bits,
whatever the target's `int` is), unsigned when either operand is; an
operand that is not evaluated (`0 && …`, `1 || …`, the other arm of `?:`)
may divide by zero. Character constants have the target's `char`
signedness. A malformed expression is an error and its group is skipped.

### 2.5 `#pragma`

`#pragma once`: the file is read once per run. Files are told apart by
their canonical path (`realpath`).

`#pragma pack()`, `(N)`, `(push)`, `(push, N)`, `(pop)` with N of 1, 2,
4, 8, 16: the preprocessor records where each takes effect, and a struct
or union is laid out with the value in force at its `{` (§4.2). A pop
with nothing pushed is ignored.

Every other pragma is ignored, and so is `_Pragma("…")` before a
declaration.

### 2.6 What is accepted and ignored

`#line` (no effect on `__LINE__`, `__FILE__` or diagnostics), `#ident`,
`#warning` beyond its warning, unknown pragmas, text after `#else` and
`#endif`.

### 2.7 Predefined macros

The prelude, a file named `<built-in>`, is read before the headers:

| macros | value |
|---|---|
| `__STDC__`, `__STDC_VERSION__`, `__STDC_HOSTED__` | 1, `201112L`, 0 |
| `__MOTE_CPARSE__` | 1: a header can tell it is read by this parser |
| `__GNUC__`, `__GNUC_MINOR__`, `__GNUC_PATCHLEVEL__`, `__VERSION__` | 12, 2, 0: vendor headers choose their attribute syntax by them, and stop with `#error` without |
| `__FILE__`, `__LINE__`, `__COUNTER__`, `__INCLUDE_LEVEL__` | as GCC's; they cannot be defined or undefined |
| `__DATE__`, `__TIME__` | `"Jan  1 1970"`, `"00:00:00"`: a run is the same every time |
| `__CHAR_BIT__`, `__SIZEOF_INT__` and the other `__SIZEOF_*__`, `__CHAR_UNSIGNED__`, `__INT_MAX__`, `__LONG_MAX__`, … | from the ABI (§4.1) |
| `__SIZE_TYPE__`, `__INT32_TYPE__`, … with `__X_MAX__` and `__X_C(c)` | the types `<stddef.h>` and `<stdint.h>` are made of, from the ABI |
| `__BYTE_ORDER__`, `__ORDER_LITTLE_ENDIAN__`, … | little-endian: every part is |
| the ABI's own (§4.1) | `__AVR__`; `__arm__`, `__thumb__`, `__ARM_EABI__`, `__ARMEL__`; `__riscv`, `__riscv_xlen` |
| the arch's, with `--target` (§4.1) | `__ARM_ARCH`, `__ARM_ARCH_6M__` or `__ARM_ARCH_8M_MAIN__`; `__AVR_ARCH__`; `__riscv_mul`, … |

The GCC built-ins vendor headers use outside function bodies are macros
that do nothing: `__builtin_expect(x, y)` is `(x)`,
`__builtin_constant_p(x)` and `__builtin_types_compatible_p(a, b)` are 0,
`__builtin_unreachable()` and `__builtin_trap()` are `((void)0)`,
`__builtin_choose_expr(c, a, b)` is `((c) ? (a) : (b))`;
`__has_attribute`, `__has_builtin`, `__has_feature`, `__has_extension`,
`__has_c_attribute`, `__has_cpp_attribute` and `__has_warning` are 0.
`__builtin_offsetof` and `__builtin_va_list` are the parser's (§3).

`-D NAME` (which is 1) and `-D NAME=VALUE` are `#define` lines of a file
named `<command line>`, read after the prelude.

### 2.8 Errors

Errors of the preprocessor, each at its line: a header that is found
nowhere or cannot be read; `#include` without a name; a malformed
`#define` (no name, a parameter twice, `##` at either end, `defined` or
a built-in as the name); an invocation with the wrong number of
arguments or without its `)`; a malformed `#if` expression; `#else`,
`#elif` or `#endif` without `#if`, or after `#else`; a group without
`#endif` at the end of its file; `#error`; an unknown directive; a
comment that does not end; a `#pragma pack` value that is none; a limit
of §8, after which the run ends and what was read so far is parsed.

## 3. Declarations

The parser reads C11 6.9's external declarations, 6.7's declarations and
nothing below a function's `{`.

### 3.1 What is read

- **Type specifiers** (6.7.2): every combination of `void`, `char`,
  `short`, `int`, `long`, `float`, `double`, `signed`, `unsigned`,
  `_Bool` in any order; typedef names; `struct`, `union`, `enum`;
  `__builtin_va_list`. GCC's spellings (`__signed__`, `__const`,
  `__volatile__`, `__restrict`, `__inline__`, `__alignof__`, …) are the
  keywords they stand for.
- **Qualifiers** (6.7.3): `const`, `volatile`, `restrict`, `_Atomic` as a
  qualifier; kept on the type they qualify.
- **Storage and function specifiers**: `typedef`, `extern`, `static`,
  `_Thread_local` (`__thread`), `auto`, `register`, `inline`,
  `_Noreturn`; `_Alignas(type)` and `_Alignas(constant)`.
- **Declarators** (6.7.6): pointers with qualifiers, arrays with a
  constant size or none, functions with a prototype (`void`, unnamed
  parameters, `...`) or without (`f()`), parentheses to any depth the
  limit allows, abstract declarators in parameters and type names. An
  array or function parameter is the pointer it is adjusted to
  (6.7.6.3p7-8); `[static 4]` and qualifiers in a parameter's brackets
  are passed over.
- **Structures and unions** (6.7.2.1): members, bit-fields (named,
  unnamed, zero-width), anonymous structs and unions, a flexible array
  member (and GNU's `[0]`), `_Static_assert` among the members, an empty
  struct (GNU).
- **Enumerations** (6.7.2.2): values that count on, constant expressions,
  an enumerator used by a later one, a trailing comma.
- **Typedefs** (6.7.8), the same one twice included (6.7p3).
- **Objects**: recorded with their type and storage class; an
  initializer is passed over (to the `,` or `;` outside brackets).
- **Functions with a body**: recorded as present (`CD_INLINE`, with their
  `static` and `inline`), the body passed over to its closing brace.
  They are not translated.
- **`_Static_assert`** (6.7.10): valued when the parser can; one that
  fails is listed as skipped ("the assertion fails here"), because it
  says the layout computed here is not the one the header counts on.
  One the parser cannot value is passed over.

A typedef name is a type only where a type may start and none has been
given yet; after that it is an ordinary identifier (a member, a
parameter or a tag may have a typedef's name).

Tags and ordinary identifiers have file scope, wherever they are
declared: a struct declared inside a parameter list is visible after it,
which C says it is not. Nothing a header for more than one translation
unit does depends on that.

Declaring a name again the same way is recorded once. Declaring it
another way (another type, another kind of thing, a second definition of
a struct or enum) is skipped, and the first stands.

### 3.2 Attributes, `__extension__`, asm

`__attribute__((…))` is passed over structurally, by its parentheses,
wherever GCC allows it: before and after specifiers, after a struct's or
enum's keyword, tag or `}`, in and after a declarator, after a
parameter, a member or an enumerator. Four attributes are read on the
way: `packed` and `aligned(N)` (§4.2), `noreturn` (the declaration's
`CDF_NORETURN`), and `mode(…)` or `vector_size(…)`, which change a type
in ways the parser does not follow, so their declaration is skipped.
`__extension__` is passed over. `__asm__("name")` after a declarator is
passed over (it renames the symbol; task 52 will want it and finds no
field for it yet). `extern "C"`, with or without braces, is passed over.

### 3.3 Constant expressions

Array sizes, enumerator values, bit-field widths, alignments,
`_Static_assert` and macros (§5) are integer constant expressions (C11
6.6), evaluated with the target's types: integer constants with their
types (6.4.4.1: the first of the constant's list that holds the value,
so `40000` is a `long` where `int` is 16 bits), character constants,
enumerators, `sizeof(type)`, `sizeof` of a declared object,
`_Alignof(type)`, `__builtin_offsetof(type, member.path[i])` (reaching
into anonymous members), casts to integer types, and the operators
with the integer promotions (6.3.1.1) and the usual arithmetic
conversions (6.3.1.8). A cast keeps its type: `(unsigned char)1` is an
`unsigned char`. Values wrap at their type's width.

A cast of an integer to a pointer type is an *address*, which stays one
until cast back to an integer; arithmetic on an address is no constant.

Not constants: floating arithmetic, `sizeof` of an expression, a
compound literal, a comma, an assignment, the address of an object,
anything with an identifier that is no enumerator.

### 3.4 What is skipped

Everything else, as an entry of the skipped list with the reason. Among
it, on purpose: `__int128`, `_Complex`, `_Float16` and the like,
`_Atomic(type)`, `typeof`, blocks (`^`), `mode` and `vector_size`,
old-style (K&R) definitions and identifier lists, variable length
arrays and sizes that are no constants, assembly at file scope, a struct
with a member whose type is incomplete (and then every struct that holds
that one by value), bit-fields that are wider than their type or of a
type that is no integer.

After a skipped declaration the parser takes up again after the next `;`
outside braces, or after the `}` of a function's body; a `{` after
`struct`, `union`, `enum` (with an optional tag) or `=` does not end the
declaration, one after a `)` does. An old-style definition is skipped to
its body's `}`.

## 4. The target's C ABI and layouts

### 4.1 The ABIs

The sizes and alignments are the target's, so one parser serves every
part. Four ABIs are built in:

| | `ilp32` | `avr` | `arm` | `rv32` |
|---|---|---|---|---|
| is | the model without a target | avr-gcc's | AAPCS32 as `arm-none-eabi-gcc` has it | the RISC-V psABI's ILP32 (ILP32E has the same types) |
| `char` | signed | signed | unsigned | unsigned |
| `short`, `int`, `long`, `long long` | 2, 4, 4, 8 | 2, 2, 4, 8 | 2, 4, 4, 8 | 2, 4, 4, 8 |
| pointer | 4 | 2 | 4 | 4 |
| `float`, `double`, `long double` | 4, 8, 8 | 4, 4, 8 | 4, 8, 8 | 4, 8, 16 |
| alignment | the size | 1 for everything | the size | the size |
| an enum is | `unsigned int` or `int` | the same (2 bytes) | the smallest type that holds its values | `unsigned int` or `int` |
| an unnamed bit-field's type aligns the record | no | no | yes (AAPCS32 8.1.7.5) | no |
| `int32_t` | `int` | `long` | `long` | `long` |
| `int16_t` | `short` | `int` | `short` | `short` |
| `size_t`, `ptrdiff_t`, `wchar_t` | `unsigned`, `int`, `int` | `unsigned`, `int`, `int` | `unsigned`, `int`, `unsigned` | `unsigned`, `int`, `int` |

`_Bool` is one byte, `long long` and `int64_t` are the same type, and
`__builtin_va_list` is a pointer's size everywhere.

With `--target PART` (or `[target] device` of the project's mote.toml,
§7.2) the ABI is that of the part's manifest: its `arch` (docs/manifest.md
§3) says which. `Avr…` is `avr`, `Arm…` is `arm`, `Rv32…` is `rv32`. The
arch also gives the macros a compiler for it predefines beside the
ABI's: `ArmV6m` gives `__ARM_ARCH 6` and `__ARM_ARCH_6M__`, `ArmV8mMain`
`__ARM_ARCH 8` and `__ARM_ARCH_8M_MAIN__`, `Avr25` `__AVR_ARCH__ 25`, and
`Rv32imac` `__riscv_mul`, `__riscv_div`, `__riscv_atomic`,
`__riscv_compressed` by its letters (`e`: `__riscv_32e`). The manifest
carries no C facts of its own: every part of one arch family has one C
ABI, and a table per manifest would be the same three tables copied.

`--abi NAME` names the ABI when no manifest does: the ESP32-C3's is
written in task 56, and until then its headers are read with
`--abi rv32`. Without either, the model is `ilp32`.

The `avr` ABI's `double` is 4 bytes and its `long double` 8, avr-gcc's
defaults since GCC 10; clang's AVR target has a 4-byte `long double`.

### 4.2 Structs and unions

Members are placed in order at a bit position that starts at 0.

A member that is no bit-field goes to the next byte, then up to its
alignment: its type's, or 1 when the struct or the member is `packed`,
at most N under `#pragma pack(N)`, at least the member's own
`aligned(N)` or `_Alignas`. Its size follows; a flexible array member's
is 0. The record's alignment is the largest of its members' and of its
own `aligned(N)`; its size is the end of the last member rounded up to
the alignment. A typedef with `aligned(N)` carries that alignment into
every use.

A bit-field of width w and declared type T (size s and alignment a in
bits, a at most 8 × N under `#pragma pack(N)`) is placed by GCC's rule
(`PCC_BITFIELD_TYPE_MATTERS`), which the three targets share:

- if w is 0, the position goes up to the next multiple of a (C11
  6.7.2.1p12);
- otherwise, in a `packed` record it is placed where the position is;
- otherwise, if `position mod a + w > s`, so that it would lie in more
  units of a than T has, the position first goes up to the next multiple
  of a.

The fields fill each byte from its least significant bit (the parts are
little-endian). A named bit-field's type aligns the record like a member
of that type would; an unnamed one's only on `arm`. On `avr`, where a is
8 for every type, a field moves only when it would not fit its type from
the byte it starts in. That is clang's AVR layout, which §9.3 checks; no
avr-gcc was at hand to confirm that it never lets such a field straddle,
so a header whose bit-fields cross the end of their type on an AVR part
is the one layout here not checked against the compiler that defines it.

In a union every member is at 0 and the size is that of the largest.

The table gives a bit-field's `bit_offset` from the start of the record
and its `offset`, the byte its first bit is in.

A record whose member has no layout (an incomplete struct, a function,
`void`) has none itself and is skipped; it stays incomplete, so pointers
to it are still good.

### 4.3 Enums

C11 6.7.2.2p4 leaves the type to the implementation. GCC's choice is
followed: `unsigned int` when no value is negative and all fit it, else
`int`, else the first of `unsigned long`, `long`, `unsigned long long`,
`long long` that holds them. On `arm`, and for an enum with
`__attribute__((packed))`, the first of `unsigned char`, `signed char`,
`unsigned short`, `short`, … that holds them. An enumerator in a
constant expression is an `int` (when it fits one).

## 5. Macros as constants

After the declarations, every object-like macro still defined, that
neither a bundled header nor the command line defined and whose
replacement list is not empty,
is expanded on its own with the final definitions, and is:

- a string constant (`CC_STRING`), when it is one or more string
  literals: their bytes, concatenated, escapes decoded. A wide string
  (`L`, `u`, `U`) is skipped;
- a floating constant (`CC_FLOAT`), when it is one floating constant,
  with a sign or parentheses: its spelling;
- an integer constant (`CC_INT`), when it is an integer constant
  expression (§3.3): its value and its C type;
- an address (`CC_ADDRESS`), when that expression is an integer cast to a
  pointer type (`((uart_hw_t *)0x40034000)`): the address and the type;
- otherwise listed as skipped, with the evaluator's reason.

A function-like macro is listed as skipped ("a function-like macro"). A
macro that expands to nothing (an include guard, a flag) is neither a
constant nor skipped. A macro that was undefined is gone; one that was
redefined has its last definition.

The constants come after the declarations in the table, in the order
their macros were first defined.

## 6. The skipped list

Each entry has the position of the declaration's first token (a macro's:
of its name in its `#define`), what it would have declared (its name
when the parser got that far, else its first tokens) and why. It is the
whole account of what a header has that the table does not: `mote
bindgen` turns it into its report.

## 7. The command, the table, the dump

### 7.1 `mote cparse`

```
mote cparse FILE.h... [--target PART | --abi NAME] [-I DIR]... [-D NAME[=VALUE]]...
            [-E | --skipped | --deps | --asserts] [-v]
```

| option | |
|---|---|
| `--target PART` | the ABI and arch macros of the part's manifest (§4.1) |
| `--abi NAME` | `ilp32`, `avr`, `arm` or `rv32`; before `--target` and the project's part |
| `-I DIR`, `-IDIR` | a search directory (§7.3), in order |
| `-D NAME`, `-D NAME=VALUE`, `-DNAME…` | a macro defined before the headers |
| `-E` | print the preprocessed tokens, a line per source line, and parse nothing |
| `--skipped` | the ABI line, the skipped list and the summary only |
| `--deps` | the files read, in the order first read; a bundled header as `<name>` |
| `--asserts` | the layouts and constants as `_Static_assert` lines (§9.3) |
| `-v` | also what the bundled headers declare |

Several headers are one translation unit, in order. The exit code is 0,
1 when an error was reported (the dump is still printed), 2 for a bad
command line, an unknown ABI or target, or when no header could be read.

### 7.2 `[c] headers`

```toml
[c]
headers = ["vendor/include", "vendor/soc/include"]
```

The mote.toml is the one in the directory of the first header or the
nearest above it, as a program's is found. `headers` is an array of
directories, relative to the mote.toml, searched after the `-I`
directories. `defines`, an array of `NAME` or `NAME=VALUE`, are macros
defined after the `-D` ones (docs/bindgen.md §5.1). Other keys of `[c]`
(`stack_bound`: task 52) are not this pass's. `[target] device` of that file names the part when `--target`
and `--abi` do not. `cparse_toml_headers()` reads the table for the
tasks that run the parser at comptime.

### 7.3 The search

`#include "f"`: the directory of the including file, then as `<f>`.
`#include <f>`: the `-I` directories in order, the `[c] headers`
directories in order, the bundled headers. `#include_next`: on from the
directory after the one the including file was found in. An absolute
path is itself.

### 7.4 The bundled headers

Found last, so a C library on the search path is used instead. The
freestanding headers of C11 4p6, written from the standard's synopses on
the prelude's macros: `<stdint.h>`, `<stddef.h>`, `<stdbool.h>`,
`<stdarg.h>`, `<limits.h>`, `<stdalign.h>`, `<stdnoreturn.h>`,
`<iso646.h>`, and `<inttypes.h>`'s `PRI` macros. And, because vendor
headers include them for a handful of names and no SDK ships a C
library's headers, the declarations of C11 7 for `<stdio.h>`,
`<stdlib.h>`, `<string.h>`, `<errno.h>`, `<time.h>`, `<wchar.h>` (SDL3's
`SDL_stdinc.h` includes it: `wint_t`, `mbstate_t` and the `wcs` functions)
and `<assert.h>`,
POSIX's `<sys/types.h>`, `<sys/time.h>`, `<sys/param.h>`, and the
attribute macros of the BSDs' `<sys/cdefs.h>` (`__packed`,
`__always_inline`, `__unused`, …). `time_t` is 64 bits, as newlib has it;
`FILE` is an incomplete struct; `errno`'s values are not there. The
least and fast types of `<stdint.h>` are the exact-width ones.

What they declare is in the table with `builtin` set and is left out of
the dump without `-v`.

### 7.5 The table

`struct cparse` (src/cparse.h): `decls`, in source order with the
constants last; `skips`; `files`; the ABI. A declaration (`struct cdecl`)
is a typedef, a struct or union defined, an enum defined, a function, an
object, a function with a body, or a constant. Types (`struct ctype`)
are immutable trees: a basic kind, a pointer, an array, a function with
its parameters, a struct or union (`struct crecord` with its fields,
their offsets, the size and alignment), an enum (`struct cenum`), or a
typedef name over its type, each with its qualifiers. `ctype_layout()`
gives any type's size and alignment, `ctype_resolve()` looks through
typedefs, `ctype_text()` writes a declaration the way C does,
`cparse_find()` finds a declaration by name.

### 7.6 The dump

```
abi ilp32: char signed, short 2, int 4, long 4, long long 8/8, pointer 4, float 4, double 8/8, long double 8/8, enums int
a.h:3: typedef word = unsigned int: size 4, align 4
a.h:4: struct flags: size 8, align 4
       0.0 :3  unsigned int ready
       0.3 :5  unsigned int count
       4       word value
a.h:9: enum color: unsigned int
         RED = 0
a.h:10: fn int write(const void *buf, word n)
a.h:11: var extern const word limit
a.h:12: inline static inline int twice(int a)
a.h:1: const A = 255 (0xff): unsigned int
a.h:2: const NAME = "abc": string
skipped:
  a.h:13: __int128 big ;: __int128 is not supported
summary: 1 typedefs, 1 structs, 0 unions, 1 enums, 1 functions, 1 variables, 1 with a body, 2 constants, 1 skipped
```

A member's line is its byte offset, for a bit-field `byte.bit :width`
with the bit counted from the least significant. An anonymous struct,
union or enum is `<anon N>`, numbered in the order met. An unsigned
constant of 10 or more is also printed in hexadecimal; an address as
`0x… : address TYPE`.

## 8. Limits

| limit | | what it bounds |
|---|---|---|
| `CPP_MAX_INCLUDE_DEPTH` | 64 | nested `#include` |
| `CPP_MAX_INCLUDES` | 8192 | `#include` directives carried out in one run |
| `CPP_MAX_FILES` | 2048 | distinct files read |
| `CPP_MAX_DIRS` | 256 | search directories |
| `CPP_MAX_COND_DEPTH` | 64 | `#if` groups open in one file (256 over all files) |
| `CPP_MAX_EXPAND_DEPTH` | 200 | macro expansions open at once |
| `CPP_MAX_PARAMS` | 127 | parameters of a macro (C11 5.2.4.1) |
| `CPP_MAX_EXPANSION` | 65536 | tokens of one replacement, of one invocation's arguments, of an `#if` line |
| `CPP_MAX_WORK` | 8 000 000 | token steps of the whole run: what bounds a replacement that grows without ever getting long |
| `CPP_MAX_TOKENS` | 2 000 000 | tokens handed to the parser |
| `CPP_MAX_PACK_DEPTH` | 16 | `#pragma pack(push)` |
| `CPARSE_MAX_DEPTH` | 64 | nesting of declarators, parameter lists, struct bodies and expressions; derivations and typedefs of one type; array and function declarators of one declarator |
| `CPARSE_MAX_SIZE` | 2^31 − 1 | bytes of an object, elements of an array |
| `OPTS_MAX_C` | 128 | `-I` and `-D` on a command line, each |

A preprocessor limit is an error that names it and ends the run (what
was read is still parsed). The parser's depth limit is an error that
names it and skips the declaration. The largest run in the tree, the
pico-sdk's headers for the RP2350, is 100 files and 41 000 macros.

Recursion: the expansion of a macro's arguments recurses once per open
expansion (`CPP_MAX_EXPAND_DEPTH`); the `#if` evaluator and the parser
recurse once per nesting level they count against `CPARSE_MAX_DEPTH`;
walks over a type recurse to the type's depth, which the parser bounds
when it makes the type. Brackets are skipped by a loop.

## 9. Tests

`test/cparse/run.sh MOTE ROOT` (a line of `./test/run.sh`) runs the
first two.

### 9.1 Golden headers

Every `.h` under `test/cparse/` outside `inc/` and `vendor/` is a golden
case of `test/golden.sh`, like a `.mt` case: its first line names the
command (`// mote: cparse -E`), its `.expected` holds stdout, stderr and
the exit code, and `// error@LINE:` annotations state its errors.
`run.sh` requires at least 80 of them. `pp/` is the preprocessor (most
through `-E`; the examples of C11 6.10.3.5 with the results the standard
gives; the errors as `err_*`), `decl/` the declarations, `layout/` the
layouts on each ABI, `const/` the constants, `skip/` what is skipped and
how the parser recovers, `proj*/` `[c] headers`, `cmd/` the command line.

### 9.2 Vendor headers

`test/cparse/vendor/run.sh MOTE`: the headers Phase 3 needs, read without
an error or a warning (exit 0, nothing on stderr), the skipped list of
each run golden in `vendor/expected/`:

| run | headers | as |
|---|---|---|
| `esp32c3` | ESP-IDF's `esp_wifi.h`, `esp_bt.h`, `esp_err.h`, `esp_log.h` and what they include | `--abi rv32` |
| `rp2040` | the pico-sdk's `hardware/*.h` that the RP2040 has | `--target rp2040` |
| `rp2350` | the pico-sdk's `hardware/*.h` that the RP2350 has | `--target rp2350` |

The headers are test inputs, not code of the compiler: the subset each
run reads, copied by `vendor/fetch.sh` from the tags and commits named in
`vendor/config.sh`, with each repository's licence, and `vendor/README.md`
saying so. Beside them, in `vendor/hand/`, are the files a build would
generate or a toolchain would bring, written by hand, minimal and
commented: ESP-IDF's `sdkconfig.h`, the three newlib headers ESP-IDF's
wrappers go on to (`reent.h`, `sys/reent.h`, `machine/endian.h`), and the
pico-sdk's `pico/version.h` and `pico/config_autogen.h`.

### 9.3 The compilers' word

`test/cparse/abi_check.sh MOTE ROOT` (not in the suite: it needs the
cross compilers) has C compilers of the targets check every number of
the `decl/`, `layout/` and `const/` cases: `mote cparse --asserts` writes
each size, alignment, member offset, enumerator and constant (value, and
type through `_Generic`) as a C11 `_Static_assert`, and the compiler
reads them after the header itself. `arm`: `arm-none-eabi-gcc`; `rv32`:
clang's `riscv32`; `avr`: clang's `avr` (but for `long double`, §4.1);
`ilp32`: clang's `mipsel`, whose o32 ABI has the model's numbers. A
bit-field's own position cannot be asserted in C; the sizes and the
offsets of the members after it are.

The `-E` cases were compared with `clang -E` when written.

### 9.4 Fuzzing

`CMD=cparse ./test/fuzz_lex.sh 60` (and `ARGS=-E` for the preprocessor
alone; two entries of CI's fuzz matrix): mutations of the golden headers
with a dictionary of directives and declaration fragments, under ASan
and UBSan; a crash, a sanitizer report, an exit code above 1 or ten
seconds on one input fails it.

## 10. For the tasks that read the table

- Task 52 (`extern "C"`, c-layout structs) can check a Mote struct
  against `struct crecord`: `size`, `align`, each field's `offset`. A
  record with a bit-field has `bit_width >= 0` on it.
- Task 54 (`mote bindgen`, docs/bindgen.md) walks `decls` in order; `builtin` marks what
  the bundled headers declared; a constant's `type` is its C type;
  `skips` is its report. Names are the header's, verbatim.
- An ESP32-C3 manifest with an `arch` that starts with `Rv32` (task 56)
  makes `--target esp32c3` work as it is; `vendor/config.sh` then names
  the part instead of `--abi rv32`.
- A function's parameters are already adjusted; `noproto` marks `f()`.
- Not in the table yet: asm labels, the `weak`, `section` and `format`
  attributes, the values of initializers.
