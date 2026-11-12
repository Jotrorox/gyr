// The cpu engine's places (docs/program.md §17.2): every loaded program
// gets a state slot, the machine of its place, in declaration order; a
// program past the family's slots is refused, naming the ones taken.

use std.program.{Span, Msg, msg, put, put_num, put_name, fail}

pub struct Use {
    pub name: [u8; ..32],
    pub sp: Span,
    pub block: u8,
    pub img: Image,
}

pub struct Placement {
    pub block: u8,
    pub machine: u8,
    pub offset: u8,
}

pub type Places = [Placement; ..32]

#[comptime]
pub fn assign(uses: &[Use]) -> Places {
    var out: Places = []
    for i in 0..uses.len() {
        if i as u32 >= MACHINES {
            var m = msg("program ")
            put_name(&mut m, &uses[i].name)
            put(&mut m, " needs a state slot of the cpu engine, which runs ")
            put_num(&mut m, MACHINES as u64)
            put(&mut m, " programs on this part, each in isr mode on a compare of its own: ")
            for k in 0..MACHINES as usize {
                if k > 0 {
                    put(&mut m, ", ")
                }
                put_name(&mut m, &uses[k].name)
                let isr = (uses[k].img.code[MAX_CODE - 1] & 0x8000) != 0
                put(&mut m, if isr { " (isr mode, compare " } else { " (a burst, slot " })
                put_num(&mut m, k as u64)
                put(&mut m, ")")
            }
            fail(uses[i].sp, &m)
        }
        // isr mode (the step table's mark at the end of the code, isr.mt):
        // block 1 + slot, the slot's compare channel (docs/program.md §17.11)
        let isr = (uses[i].img.code[MAX_CODE - 1] & 0x8000) != 0
        out.push(Placement { block: if isr { 1 + i as u8 } else { 0 }, machine: i as u8, offset: 0 })
    }
    out
}
