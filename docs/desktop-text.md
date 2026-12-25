# Desktop text

`gfx.sysfont` locates installed fonts. Gyr reads the selected files,
shapes the text and renders the glyphs. The GUI application loop and Code
use a primary face, a CJK fallback and an optional set of colour emoji
and script faces. Applications with bundled fonts can use the same
renderer without consulting the operating system.

## Use the desktop fallback set

Initialise the faces once, outside the draw loop. Keep the byte buffers,
the array of extra faces and the mapping owner alive while drawing.

```gyr
use gfx
use gfx.layout
use gfx.sysfont

var primary_bytes: [u8; >..] = []
var fallback_bytes: [u8; >..] = []
var extra_bytes: [u8; >..] = []
let primary = sysfont.text(&mut primary_bytes)
var fallback = sysfont.fallback(&mut fallback_bytes)
let owner = sysfont.open_fallbacks()
let extra = sysfont.faces(&owner, &mut extra_bytes)
fallback.cascade = Some(&extra)

// Inside a frame, using the same faces and size for layout and drawing.
let label = "مرحبا 👩‍💻"
let width = layout.measure_text_fb(&primary, &fallback, 20.0, label)
let _ = gfx.text_fb(&mut renderer, &primary, &fallback, 20.0, 16.0, 32.0, label, gfx.rgb(0x202020))

// After the final draw with these faces.
sysfont.close_fallbacks(owner)
```

`sysfont.mono` chooses a fixed-pitch primary for a code editor. The three
convenience loaders (`text`, `mono`, `fallback`) use a small generated
`gfx.testfont` face if no usable system match loads. Pass the corresponding
byte buffer to `sysfont.is_builtin` to detect that case. The extra faces
are optional. The set looks for colour emoji, then Arabic, Hebrew,
Devanagari and Thai. It skips a script when an earlier extra face already
covers the sample character. This is a startup selection. Applications
with other coverage requirements can choose additional faces themselves.

## Find a specific face

`sysfont.discover(request)` returns an optional `Match` with a UTF-8
`path` and a zero-based collection `index`. Use `Request.Text`,
`Request.Mono`, `Request.ColorEmoji` or `Request.Character(cp)` for a
Unicode scalar. `sysfont.load(&match, &mut bytes)` copies the file into
caller-owned storage and parses that index. Both steps can fail, for
example if a font was removed. Use `discover_in(root, request)` to
confine the search to a particular directory.

| Host | First choice | Directory fallback |
| --- | --- | --- |
| macOS | Core Text UI roles and character substitution, using the selected font URL | User, local and system Library/Fonts directories |
| Linux | Fontconfig through `fc-match` with a family or charset pattern, if installed | XDG and home font directories, then local and system share/fonts |
| Windows | Per-user and machine font registry entries for common UI families | LocalAppData fonts and the Windows Fonts directory |

The directory search examines up to 8,192 entries per root, skips symlinks
and checks TrueType and OpenType files and collections (up to 256 faces,
paths shorter than 1,024 bytes). It checks character coverage or role
metrics, rejects unsupported outline tables and prefers upright faces
near weight 400. For Han text, it favours coverage across simplified and
traditional characters, kana and Hangul. File path and face
index break ties. Fontconfig named instances use their underlying face.
An application that needs fixed metrics across machines should supply
its own files and face indices.

Large emoji bitmap tables can stay memory mapped. The desktop set owns
that mapping until `close_fallbacks` consumes it. For custom mappings,
`font.mapped_face` copies up to 64 MiB of the selected face's other
tables into the supplied buffer. Keep both the mapping and that buffer
alive. Use `font.parse_color` for an ordinary in-memory file that may
contain only bitmaps. `font.parse` requires outlines.

## Shape and draw

`shape.line` first tries to keep each extended grapheme in one face.
Complete coverage allows combining marks, keycaps and joiner sequences
to take part in the same lookups. A text selector (U+FE0E) prefers a
plain face. An emoji selector (U+FE0F), a keycap or a character in
U+1F1E6–U+1FAFF prefers a colour face. If no single face covers the
cluster, the shaper selects faces per scalar. A missing glyph uses the
primary face's glyph zero.

The search order is primary, then the script faces in the fallback’s
`cascade`, then the broad fallback itself. This keeps specialised marks
and ligatures available even when a generic face covers their characters.
In the two-face APIs, index 0 means the primary, 1 means the fallback
and 2 onward index the fallback's `cascade`. Use `font.face_at` to
resolve a glyph or monospace cell. `shape.line_fonts` and `gfx.text_fonts`
take an explicit ordered list of at most 256 faces instead.

The horizontal shaper applies bidirectional ordering, joining, script
reordering and OpenType substitutions. GPOS handles pair adjustments,
cursive connections, marks on bases, ligatures and marks, and contextual
positioning. The glyph's `x` and `adv` describe the pen for hit testing.
Draw at `x + dx` and `baseline + dy` in screen coordinates. `gfx.glyphs`
applies these offsets. A malformed optional positioning table can fall
back to unpositioned substitutions on screen. `shape.line_checked` reports
errors before appending a run and is used by PDF.

The fixed grid keeps its existing code point and tab widths. A combined
grapheme can draw as one glyph centred in the occupied cells. For full
run positioning, use the shaped APIs. Font coverage, script support and
the font's own substitution tables determine which sequences ligate.
For colour fonts without GSUB, the shaper also handles horizontal AAT
`morx` noncontextual and ligature substitutions on clusters of up to
32 glyphs.

## Colour glyphs

* The renderer and PDF share PNG decoding for `sbix` (including
  `dupe`) and CBDT/CBLC formats 17–19 with index formats 1–5. Display
  rendering prefers the smallest strike at or above the target size,
  then the largest available. PDF selects the largest strike.
* COLR v0 uses CPAL palette layers. COLR v1 evaluates bounded paint
  graphs, including gradients, transforms and compositing. On screen
  these rasterise at up to 96 pixels per em, with a 192-pixel side
  limit. The renderer can fall back to compatibility layers or the
  monochrome outline. SVG and JPEG colour glyphs are unsupported.
* The R8 glyph atlas stores RGBA images in four adjacent planes.
  A bitmap must fit the atlas with its padding (511 by 2,047 pixels).
  The shader preserves glyph colours and applies the text opacity.
  Palette entry 0xffff inherits the text foreground. COLR v1 cache
  entries include that foreground.

## Check the implementation

The ordinary suites run without a GPU. Generated fixtures exercise
collection indices, coverage, mark placement, malformed lookups, emoji
clusters and the colour formats shared with PDF.

```sh
build/gyr test lib/gfx/tests
build/gyr test lib/pdf/tests
build/gyr test lib/pdf/layout/tests
sh test/gfx/run.sh build/gyr "$PWD"
```

On a machine with a supported GPU, the offscreen smoke test builds its
own fonts, renders them and reads pixels back. It checks two uses of a
cached PNG strike, a red palette layer and two different foregrounds
for a COLR v1 glyph. The second command needs a Vulkan device or MoltenVK.

```sh
build/gyr run --gpu-debug lib/gfx/tests/render
build/gyr run --shader-engine spirv --gpu-debug lib/gfx/tests/render
```
