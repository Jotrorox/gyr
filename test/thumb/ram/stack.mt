// mote: stack --sim layout.mt
// mote stack with code in SRAM (docs/stack.md §10.2): unaffected; a far
// call's push {r0} counts as 4 locals of its caller (docs/thumb.md §15),
// and the statics end after .ramtext.
