# JPEG XL decoder conformance

The adapter implements the decoder command line used by the
[JPEG XL Project runner](https://github.com/libjxl/conformance).
It calls the same pure Gyr library as an application. It writes oriented
float32 NumPy images, frame metadata, previews, ICC profiles and reconstructed
JPEG files. The reference images are read only by the upstream runner.

Clone the conformance repository and follow its instructions for downloading
the binary references, including `scripts/download_and_symlink.sh`. Install
NumPy in the Python environment that runs the suite and make Little CMS 2
available to the runner. For example, on macOS with Homebrew, set
`LCMS2_LIB_PATH="$(brew --prefix little-cms2)/lib/liblcms2.dylib"` and
export it before running the check.

From the Gyr repository root, run

```sh
sh lib/img/jxl/conformance/check.sh /path/to/conformance
```

Set `PYTHON` to select the interpreter or pass a second argument to select
the compiler (default `build/gyr`). The check builds in a temporary directory
and runs both main manifests with the upstream tolerances and no lax mode.
It does not download any files or update the references.

At revision `b1d0f990b03e57bf6d137c365cd5dc8b470b9191` Level 5 contains
24 cases and Level 10 contains 27. The manifests overlap. Passing both
covers these test vectors and the checks performed by that runner. It
does not certify acceptance of every legal file or measure encoder quality.
For the separate RGBA8 and encoder comparisons, see [interop](../interop/README.md).
