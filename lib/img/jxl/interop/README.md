# JPEG XL encoder and decoder interoperability

Run from the Gyr repository root with `djxl` on PATH and a local checkout of
[libjxl/conformance](https://github.com/libjxl/conformance). The optional
second argument names the Gyr executable and defaults to `build/gyr`.

```sh
sh lib/img/jxl/interop/check.sh /path/to/conformance
```

The check uses the checkout's `testcases/main_level10.txt` and `input.jxl`
files. It never downloads data. With libjxl 0.13.0 and conformance revision
`b1d0f990b03e57bf6d137c365cd5dc8b470b9191` this covers 27 unique inputs
and 168 displayed frames, including all frames of three animations. The
level 5 inputs are duplicates.

The script asks `djxl` for float32 NumPy output, choosing sRGB for XYB and
preserving the file encoding otherwise. The Gyr comparator reads those
arrays directly, checks the frame count and oriented dimensions, and
converts the reference to straight RGBA8 without dithering. It uses the
same inverted CMYK conversion as `img` and compares spot inks after rendering.

Each input must stay within one byte value per channel and RMS error 0.1
on the 0–255 scale. For premultiplied colours whose alpha rounds to zero,
division by tiny alpha can magnify rounding, so the RGB limit is two.
These are regression thresholds for the library's RGBA8 output. The check
does not measure the upstream floating-point conformance tolerances or
compare animation timing and ICC metadata.

The same command generates four VarDCT files and a three-frame lossless
animation in a temporary directory, then decodes them with both readers.
The VarDCT cases include an XMP container, partial 8×8 blocks, lossless
alpha and groups crossing both 256- and 2048-pixel boundaries. One file uses
two Butteraugli refinements. Another covers all 27 transform strategies
in a single image with one AC group per strategy.

The script also transcodes the cafe, grayscale_jpeg and bench_oriented_brg
JPEGs. It checks byte-exact reconstruction independently in Gyr and
`djxl`. When the upstream JPEGs are absent, it extracts the originals
from the official JPEG XL inputs with `djxl`.

The writer checks also verify every RGBA16 and binary32 sample in both decoders and compare RGB and grey ICC profiles extracted by `djxl` byte for byte. For the
upstream floating-point, ICC, metadata and JPEG reconstruction checks, run
the [conformance adapter](../conformance/README.md).

Set `JXL_CJPEG=1` with libjpeg-turbo's `cjpeg` on PATH to generate 144 more
JPEGs. This combines six image sizes, four YCbCr sampling layouts, grey
and RGB, sequential and progressive scans, and runs with and without restart
markers. Both readers must reconstruct each JPEG byte for byte.
