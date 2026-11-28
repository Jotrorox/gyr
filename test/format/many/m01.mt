// mote: fmt --check m02.mt m03.mt m04.mt m05.mt m06.mt m07.mt m08.mt m09.mt m10.mt m11.mt m12.mt
// Twelve files in one run: each adds two to the source table (the file
// and its formatted text), which grows and moves; fmt_text read the file
// it formats through a pointer into the old table (a use after free that
// AddressSanitizer reports and a plain build may survive).
fn f01() -> u8 { 1 }
