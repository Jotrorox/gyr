// mote: cparse -I ../inc/override --abi rv32
// The mote.toml is found from a subdirectory; -I comes before [c]
// headers (vendor_types.h is the one of inc/override); --abi overrides
// the project's part.
#include <vendor.h>
struct reading { char channel; vendor_word value; };
