// mote: cparse --abi arm
// Where plain char is unsigned (AAPCS32), '\xff' is 255.
#define CH_HIGH '\xff'
#define CH_HIGH_OCT '\377'
#define CH_A 'A'
#define CH_COMPARE ('\xff' > 0)
