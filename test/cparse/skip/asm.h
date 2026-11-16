// mote: cparse
// Assembly at file scope is skipped; an asm label on a declaration is
// passed over (it renames the symbol, which the declaration still is).
__asm__(".global sym\n" "sym: ret\n");
asm("nop");
int labelled(void) __asm__("real_name");
extern int data __asm("real_data");
int after;
