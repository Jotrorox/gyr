// mote: cparse -E
// pp-numbers, strings and characters with prefixes (C11 6.4.4.4, 6.4.5,
// 6.4.8): each is one token whatever is in it.
1 1u 1UL 0x1F 0b11 017 1.5 1.5f 1e10 1e+10 0x1p-3 .5 1.e5 123abc 0x 1..2
'a' '\'' '\\' '\n' '\x7f' L'w' u'x' U'y' 'ab'
"s" "with \" quote" "" L"wide" u8"utf8" u"u16" U"u32"
"adjacent" "strings" "stay" "apart"
u8 L u x
a+++b a->b a<<=b a>>=b a...b a##b a&&b a||b a!=b a<=b a>=b a==b
#define SHOW(x) #x
SHOW(L'w') SHOW(u8"s") SHOW(1e+10)
@ ` \
