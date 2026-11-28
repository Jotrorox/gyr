// mote: cparse --abi aarch64
// The bundled <wchar.h> (docs/cparse.md 7.4): what SDL3's SDL_stdinc.h needs of it.
#include <wchar.h>
struct text { wchar_t c; wint_t w; };
size_t length(const wchar_t *s);
