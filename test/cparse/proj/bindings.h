// mote: cparse
// In a project, [c] headers of mote.toml lists the directories #include
// searches, and [target] device names the part whose ABI is used: here
// the ATtiny85's, where an unsigned int is two bytes.
#include <vendor.h>
struct reading { char channel; vendor_word value; };
