// mote: cparse
// String constants: adjacent literals are one (C11 5.1.1.2 phase 6),
// escapes are decoded (6.4.4.4), a macro inside is expanded first.
#define VERSION_MAJOR "1"
#define VERSION "v" VERSION_MAJOR ".2"
#define SIMPLE "hello"
#define EMPTY_STRING ""
#define ADJACENT "one" " " "two"
#define ESCAPES "tab\there\nnewline \"quoted\" back\\slash"
#define OCTAL_HEX "\101\x42\0C"
#define QUESTION "what\?"
#define UNICODE "café"
#define WIDE L"wide"
#define UTF8 u8"utf8"
#define STRINGIZED_NAME STR(name)
#define STR(x) #x
#define PAREN_STRING ("not a constant: parentheses are an expression")
