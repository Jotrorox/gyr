# Writing PDFs

Add `pdf = { lib = "pdf" }` under `[deps]` in a host project's
`gyr.toml`. This pure Gyr package writes PDF 1.4 into a growable byte
array. Pass the result to a file, an HTTP response or standard output.
No system font lookup, PDF service or external library is required.

To generate a printable A4 [invoice](../../examples/invoice/src/main.gyr)
with line items, totals and payment instructions, run the following from
the repository root.

```sh
build/gyr run --locked examples/invoice > invoice.pdf
```

## A report with page breaks

`page` starts a new sheet. Coordinates are points (72 per inch) from the
top left, with y increasing downwards. Text positions refer to the
baseline. Use 612 × 792 points for US Letter or 595.28 × 841.89 for A4.
Swap the dimensions for landscape. This example writes a report to stdout.

```gyr
use os.stdio
use pdf

fn report(body: &[u8], out: &mut [u8; >..<]) -> Result<(), pdf.Error> {
    var doc = pdf.new()
    var rest = body
    loop {
        pdf.page(&mut doc, 612.0, 792.0)?
        pdf.text(&mut doc, 54.0, 72.0, pdf.Font.HelveticaBold, 18.0, "Field notes")?
        pdf.line(&mut doc, 54.0, 86.0, 558.0, 86.0)?
        var y: f32 = 110.0
        while rest.len() > 0 && y <= 738.0 {
            let (line, tail) = pdf.wrap(pdf.Font.Helvetica, 11.0, 504.0, rest)?
            pdf.text(&mut doc, 54.0, y, pdf.Font.Helvetica, 11.0, line)?
            rest = tail
            y += 15.0
        }
        if rest.len() == 0 { break }
    }
    pdf.write(&doc, out)
}

fn main() {
    var out: [u8; >..<] = []
    report("West garden\nFirst blooms on the pear trees.", &mut out).unwrap()
    stdio.write_out(&out).unwrap()
}
```

`text` aligns the left edge and `text_right` aligns the end of the line
at x. Use `text_width(font, size, bytes)` for the advance in points.
`wrap` returns two slices of the input. It breaks at ASCII spaces,
CR, LF and CRLF, omits trailing spaces and splits overlong words at
grapheme boundaries. A nonempty input always advances, even when a
single grapheme is wider than the column.

The viewer supplies the standard fonts `Helvetica`, `HelveticaBold` and
`Courier`. Single lines take UTF-8 text representable by printable
WinAnsi characters, including accented Latin letters, curly quotes
and the euro sign. Invalid UTF-8 returns `Error.InvalidUtf8`. Controls,
line breaks in a single line and characters outside this set return
`Error.UnsupportedCharacter`. Use an embedded face for other scripts.

## OpenType fonts, Unicode and colour emoji

The [Unicode example](../../examples/pdf_unicode/src/main.gyr) accepts
UTF-8 text followed by one or more font files. Supply fonts that cover
your text and that you have permission to embed.

```sh
build/gyr run --locked examples/pdf_unicode -- 'Hello κόσμε Привет' DejaVuSans.ttf > hello.pdf
build/gyr run --locked examples/pdf_unicode -- 'Café 👩‍💻 1️⃣' Text.otf NotoColorEmoji.ttf > emoji.pdf
```

Parse a font once and pass `pdf.Font.Embedded(&face)` to `text`,
`text_right`, `text_width` or `wrap`. To mix scripts, pass a list of
faces in preference order. The first face covering a character normally
wins. The shaper keeps joiners and internal right-to-left spaces with
their run. For emoji sequences such as keycaps and families it prefers
a colour face covering the entire cluster. U+FE0F requests emoji
presentation and U+FE0E keeps the normal font order. This example takes
the paths to two font files and writes a bilingual greeting.

```gyr
use os.file
use pdf

fn greeting(latin_path: &[u8], cjk_path: &[u8]) {
    var latin: [u8; >..] = []
    var cjk: [u8; >..] = []
    file.read_to(latin_path, &mut latin).unwrap()
    file.read_to(cjk_path, &mut cjk).unwrap()
    let faces = [pdf.opentype(&latin).unwrap(), pdf.opentype(&cjk).unwrap()]
    var doc = pdf.new()
    pdf.page(&mut doc, 612.0, 792.0).unwrap()
    pdf.text(&mut doc, 54.0, 72.0, pdf.Font.Fallback(&faces), 18.0, "Hello 世界").unwrap()
    var out: [u8; >..<] = []
    pdf.write(&doc, &mut out).unwrap()
    file.write_all("hello.pdf", &out).unwrap()
}
```

Keep the faces and their original bytes alive and unchanged through the
last `write`. The document copies the text as you draw and shares
embedded fonts and glyphs across pages. `pdf.opentype` chooses the
default instance and the first face in a collection. Use `pdf.truetype`
to require a standalone font with TrueType outlines.

### Variable fonts

Use `pdf.variable` to select an instance by four-byte OpenType axis tags.
For example, the following lines draw two weights from one byte array.

```gyr
let regular = pdf.opentype(&data)?
let bold = pdf.variable(&data, &[pdf.Axis { tag: "wght", value: 700.0 }])?
pdf.text(&mut doc, 54.0, 72.0, pdf.Font.Embedded(&regular), 18.0, "Regular")?
pdf.text(&mut doc, 54.0, 96.0, pdf.Font.Embedded(&bold), 18.0, "Bold")?
```

Axis values use the font's design units. Unspecified axes keep their
defaults. The reader clamps finite values to each axis's range and rejects
unknown or duplicate tags and nonfinite values. It supports up to 64 axes,
including cross-axis mappings in `avar` version 2. The selected coordinates
affect TrueType `gvar` outlines, CFF2 blends, horizontal advances, font
metrics, layout features, positioning and variable colour paints.
The PDF contains fixed instances, so a reader can display the result
without a variable font engine.

The [type specimen](../../examples/pdf_variations/src/main.gyr) takes
two variable fonts with a weight axis, a colour emoji font and two text
fonts covering Devanagari and Arabic, in that order. Supply your own files.

```sh
build/gyr run --locked examples/pdf_variations -- \
  InterVariable.ttf SourceSerif4Variable.otf Noto-COLRv1.ttf \
  Devanagari.ttf Arabic.ttf > specimen.pdf
```

### Embedding and colour

| Input | PDF representation |
| --- | --- |
| Standalone TrueType at its default instance via `opentype` | Complete font with a CID-to-glyph map |
| CFF1, CFF2, TrueType collections and TrueType with explicit axes | CID-keyed Type 2 subset with resolved outlines and widths, without hints |
| COLR v0 and CPAL | Vector layers from the default palette with opacity and foreground colour |
| COLR v1 | Rasterized paints up to 192 pixels on the longest side, with a soft mask |
| CBDT/CBLC or sbix with PNG images | Highest available resolution for each glyph, with a separate opacity mask |

Colour faces use Type 3 fonts with up to 255 glyphs each. Repeated
uses of the same glyph, text and colour share its drawing or bitmap.
The COLR v1 renderer handles solid fills, linear, radial and sweep
gradients, clipping, transforms, variable values and all 28 composite
modes. Use the document fill colour to set the foreground. Large
enlargements can show pixels. SVG glyphs and non-PNG sbix images
are unsupported.

For colour fonts without GSUB, the writer can combine an emoji cluster
using horizontal AAT `morx` ligatures and noncontextual substitutions
(types 2 and 4). The writer returns `Error.RestrictedFont` for restricted
or bitmap-only embedding permissions and for subsets of fonts with
the OS/2 no-subsetting flag.

### Text layout and extraction

The writer uses [Gyr's font reader](../gfx/src/font/font.gyr),
[shaper](../gfx/src/shape/shape.gyr) and [grapheme boundaries](../gfx/src/grapheme/grapheme.gyr).
It accepts all Unicode scalar values, including supplementary planes.
Format 14 in `cmap` selects alternate glyphs for variation sequences.
Missing visible glyphs return `Error.MissingGlyph`. Embedded fonts include
UTF-16BE ToUnicode maps for copy and search. For words with reordered or
expanded glyphs, ActualText records the original text. Readers can differ
in the order they extract numbers mixed with right-to-left text.

Measurement, wrapping and drawing share horizontal layout. Each line
uses Unicode 17 bidirectional ordering, including embeddings, overrides,
isolates, paired brackets and mirroring. The shaper applies Unicode joining
types, Syriac Alaph forms, Indic syllable and reph reordering, split vowels,
Khmer and Myanmar consonant ordering, Hangul composition and decomposition,
and Thai and Lao vowel handling.

The writer uses each script's default language unless you select a
four-byte OpenType language tag, for example
`let urdu = pdf.language(face, "URD ")?`. Both substitution and positioning
fall back to the default language when the tag is absent. GSUB types 1–8
and GPOS types 1–9 use GDEF filtering, mark sets and variation-dependent
features. GPOS kerning takes precedence over legacy kerning.

Layout selects the first alternate and follows up to four levels of
contextual actions. It skips pixel-specific device corrections. Script
rules cover common syllable patterns. Unusual conjuncts, historic scripts
and fonts that rely on other AAT operations may need additional rules.

## Vector drawing

`fill_color` and `stroke_color` take red, green and blue bytes. Text
uses the fill colour. Each page starts with black fill, black stroke
and a 1 pt line width. `line_width` takes points, with zero for a
device hairline. `line` strokes a segment. `rect(x, y, width, height)`,
`circle(cx, cy, radius)` and `path` take the document first and a
`Paint` mode last. Choose `Stroke`, `Fill` or `FillStroke`. Fills use
the nonzero winding rule.

```gyr
let curve = [
    pdf.Segment.Move([54.0, 210.0]),
    pdf.Segment.Cubic([90.0, 160.0, 140.0, 230.0, 190.0, 150.0]),
    pdf.Segment.Line([190.0, 210.0]),
    pdf.Segment.Close,
]
pdf.fill_color(&mut doc, 220, 244, 238)?
pdf.stroke_color(&mut doc, 0, 112, 99)?
pdf.path(&mut doc, &curve, pdf.Paint.FillStroke)?
```

A path starts with `Move`. Each `Cubic` takes two control points and
an endpoint. All points are absolute. Another `Move` starts a subpath.

## Lifetime and limits

- Drawing and exporting require a page. `page_count` includes the current
  page. `write` replaces its output on success and keeps the document
  available for further drawing. `clear` resets the document to zero pages.
- Page dimensions range from 3 to 14,400 pt. Coordinates range from
  −32,767 to 32,767 pt and print to three decimal places. Sizes must
  be finite. Font sizes range from 0.001 to 32,767 pt.
- The flat page tree supports up to `MAX_PAGES` (8,191) sheets. One line
  can contain up to 65,535 Unicode scalars. A document can embed up to
  256 faces with 65,535 distinct glyph and source-text combinations per
  face (65,534 for a CFF subset). Exceeding these bounds or the signed
  32-bit file size budget returns `Error.TooLarge`.
- Size the Gyr data stacks for the uncompressed drawing commands, page
  descriptors, output, shape buffers and temporary object offsets.
  Allow four bytes per pixel for decoded emoji plus space for the
  uncompressed PDF image streams, font data and text mappings.
  Insufficient space returns `Error.OutOfMemory` before replacing output.

Run `./test/run.sh pdf` to test the writer and check all three examples.
The tests build their font fixtures in Gyr and require no installed fonts.
