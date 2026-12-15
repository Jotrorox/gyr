#!/bin/sh
# The HTML and Markdown renderers, project discovery and file output.
set -eu
gyr=$1
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-doc.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir -p src/nested src/.hidden examples empty
printf '[package]\nname = "sample"\n' >gyr.toml
printf 'broken\n' >examples/bad.gyr
printf 'broken\n' >src/.hidden/bad.gyr
cat >'src/a&b.gyr' <<'GYR'
//! Read <values> & write them.
//
//     let x = get(&value)

// Never insert </p><script> or & as markup.
pub fn get(value: &u8) -> u8 { body_only() }
fn body_only() -> u8 { 1 }
pub struct Value {
    // The public field.
    pub x: u8,
    pub y: u8, // Height < 256.
    hidden: u8, // Internal field.
}
GYR
cat >src/nested/b.gyr <<'GYR'
// A duplicate name in another file.

/// A generic identity.
pub fn get<T>(value: T) -> T { value }
GYR

"$gyr" doc
grep -Fq '<!doctype html>' doc.html
grep -Fq '<style>' doc.html
grep -Fq '<summary><strong><span>src/</span>a&amp;b.gyr</strong></summary>' doc.html
grep -Fq '<summary><strong><span>src/nested/</span>b.gyr</strong></summary>' doc.html
grep -Fq 'Read &lt;values&gt; &amp; write them.' doc.html
grep -Fq '<pre><code>let x = get(&amp;value)</code></pre>' doc.html
grep -Fq '&lt;/p&gt;&lt;script&gt;' doc.html
grep -Fq 'pub fn get&lt;T&gt;(value: T) -&gt; T' doc.html
grep -Fq 'A generic identity.' doc.html
grep -Fq 'The public field.' doc.html
grep -Fq 'Height &lt; 256.' doc.html
if grep -E '(<link | src=|@import|body_only|hidden: u8|Internal field|</p><script>)' doc.html; then exit 1; fi
# Every index entry has exactly one target, even on identical source lines.
sed -n 's/^<a href="#\([^"]*\)".*/\1/p' doc.html >links
sed -n 's/^<[^ ]* id="\([^"]*\)".*/\1/p' doc.html >ids
cmp links ids
[ "$(sort -u ids | wc -l)" -eq 5 ]
"$gyr" doc . -o - >again
cmp doc.html again
# again over the doc.html there: an output that is no input is written
# (Windows' stat gives every file inode 0, which is no test of that)
"$gyr" doc
cmp doc.html again

"$gyr" doc --format md
"$gyr" doc 'src/a&b.gyr' src/nested -o api.md
cmp doc.md api.md
grep -Fq '    let x = get(&value)' doc.md
"$gyr" doc --private --format=markdown -o - >all
grep -Fq 'fn body_only() -> u8' all
grep -Fq 'hidden: u8' all
grep -Fq 'Internal field.' all
grep -Fq 'Height &lt; 256.' doc.md
printf 'fn main() {}\n' >main.gyr
"$gyr" doc main.gyr --format html -o - | grep -Fq 'No public declarations'
cp main.gyr saved
ln main.gyr alias
if "$gyr" doc main.gyr -o alias 2>err; then exit 1; fi
cmp main.gyr saved
grep -q 'is an input file' err
if "$gyr" doc --format pdf 2>err; then exit 1; fi
grep -q 'unknown format' err
if "$gyr" doc empty 2>err; then exit 1; fi
grep -q 'no .gyr files' err
if "$gyr" doc src -o empty 2>err; then exit 1; fi
grep -q 'cannot open' err
if "$gyr" doc missing.gyr 2>err; then exit 1; fi
grep -q 'missing.gyr' err
if "$gyr" doc src examples 2>err; then exit 1; fi
grep -q 'bad.gyr:1' err
cmp doc.html again
echo 'doc: ok'
