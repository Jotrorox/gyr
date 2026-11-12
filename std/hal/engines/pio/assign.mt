// Resource budgeting over the whole image (docs/program.md §12.4): every
// program the image loads gets a block, a state machine and instruction
// slots. A block is one of the manifest's BLOCKS of model "pio" with
// SLOTS slots and MACHINES machines; programs are taken in the order the
// compiler gives (the order of their declarations), first fit: the
// lowest block with a free machine and room, at the lowest slot (or at
// the slot .origin names). A program whose words are those of one placed
// before shares that one's slots (and needs only a machine there). One
// that fits nowhere is refused, naming what each block holds.

use std.program.{Span, Msg, msg, put, put_num, put_name, error_note, fail}

// A program to place: its name and span for messages, the block mote.toml
// pins it to ([program.NAME] block, NONE: any) and its Image.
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

// The PIO blocks of the part: its manifest's BLOCKS of model "pio", as
// many as the runtime drives there (PIO_BLOCKS: PIO0 and PIO1 by name,
// the RP2350's PIO2 through its manifest's hooks, docs/program.md §14.5).
#[comptime]
pub fn blocks() -> u32 {
    var n: u32 = 0
    for b in BLOCKS {
        if b.model == "pio" && n < PIO_BLOCKS {
            n += 1
        }
    }
    n
}

struct Blk {
    owner: [u8; 32],      // the use whose words a slot holds, NONE: free
    machines: [u8; ..4],  // the uses running on it
}

#[comptime]
fn same_words(a: &Image, b: &Image) -> bool {
    if a.len != b.len || a.origin != b.origin {
        return false
    }
    for i in 0..a.len as usize {
        if a.words[i] != b.words[i] {
            return false
        }
    }
    true
}

// The lowest slot with n free slots after it (the origin's, when set), or NONE.
#[comptime]
fn fit(b: &Blk, n: u8, origin: u8) -> u8 {
    var at: u32 = 0
    while at + n as u32 <= SLOTS {
        if origin == NONE || origin as u32 == at {
            var free = true
            for k in 0..n as u32 {
                if b.owner[(at + k) as usize] != NONE {
                    free = false
                }
            }
            if free {
                return at as u8
            }
        }
        at += 1
    }
    NONE
}

#[comptime]
fn put_block(m: &mut Msg, k: u32) {
    put(m, "PIO")
    put_num(m, k as u64)
}

// What block k holds: "PIO0 has 12 of 32 slots free ('a' takes 0..19)".
#[comptime]
fn put_holds(m: &mut Msg, uses: &[Use], b: &Blk, k: u32) {
    put_block(m, k)
    if b.machines.len() as u32 == MACHINES {
        put(m, "'s ")
        put_num(m, MACHINES as u64)
        put(m, " state machines run ")
        for i in 0..b.machines.len() {
            if i > 0 {
                put(m, ", ")
            }
            put_name(m, &uses[b.machines[i] as usize].name)
        }
        return
    }
    var free: u64 = 0
    for s in 0..SLOTS as usize {
        if b.owner[s] == NONE {
            free += 1
        }
    }
    put(m, " has ")
    put_num(m, free)
    put(m, " of ")
    put_num(m, SLOTS as u64)
    put(m, " slots free")
    var s: usize = 0
    var first = true
    while s < SLOTS as usize {
        if b.owner[s] == NONE {
            s += 1
            continue
        }
        let o = b.owner[s]
        var e = s
        while e + 1 < SLOTS as usize && b.owner[e + 1] == o {
            e += 1
        }
        put(m, if first { " (" } else { ", " })
        first = false
        put_name(m, &uses[o as usize].name)
        put(m, " takes ")
        put_num(m, s as u64)
        put(m, "..")
        put_num(m, e as u64)
        s = e + 1
    }
    if !first {
        put(m, ")")
    }
}

#[comptime]
pub fn assign(uses: &[Use]) -> Places {
    let nb = blocks()
    var bl: [Blk; ..8] = []
    for _ in 0..nb {
        bl.push(Blk { owner: [NONE; 32], machines: [] })
    }
    var out: Places = []
    for u in 0..uses.len() {
        let us = &uses[u]
        if us.block != NONE && us.block as u32 >= nb {
            var m = msg("[program.")
            put(&mut m, &us.name)
            put(&mut m, "] block = ")
            put_num(&mut m, us.block as u64)
            put(&mut m, ": the part has ")
            put_num(&mut m, nb as u64)
            put(&mut m, " PIO blocks, 0 to ")
            put_num(&mut m, (nb - 1) as u64)
            fail(us.sp, &m)
        }
        var p = Placement { block: NONE, machine: 0, offset: 0 }
        // the words of a program placed before: its slots
        for v in 0..u {
            let k = out[v].block as u32
            if p.block == NONE && same_words(&uses[v].img, &us.img) &&
                (us.block == NONE || us.block as u32 == k) && (bl[k as usize].machines.len() as u32) < MACHINES {
                p = Placement { block: k as u8, machine: bl[k as usize].machines.len() as u8, offset: out[v].offset }
            }
        }
        if p.block == NONE {
            for k in 0..nb {
                if p.block == NONE && (us.block == NONE || us.block as u32 == k) &&
                    (bl[k as usize].machines.len() as u32) < MACHINES {
                    let at = fit(&bl[k as usize], us.img.len, us.img.origin)
                    if at != NONE {
                        p = Placement { block: k as u8, machine: bl[k as usize].machines.len() as u8, offset: at }
                        for s in 0..us.img.len as u32 {
                            bl[k as usize].owner[(at as u32 + s) as usize] = u as u8
                        }
                    }
                }
            }
        }
        if p.block == NONE {
            refuse(uses, &bl, u, nb)
        }
        bl[p.block as usize].machines.push(u as u8)
        out.push(p)
    }
    out
}

#[comptime]
fn refuse(uses: &[Use], bl: &[Blk], u: usize, nb: u32) -> never {
    let us = &uses[u]
    var m = msg("program ")
    put_name(&mut m, &us.name)
    put(&mut m, " needs ")
    put_num(&mut m, us.img.len as u64)
    put(&mut m, " instruction slots")
    if us.img.origin != NONE {
        put(&mut m, " from slot ")
        put_num(&mut m, us.img.origin as u64)
    }
    put(&mut m, " and a state machine of the PIO engine: ")
    var other: usize = 0xFFFF
    var first = true
    for k in 0..nb {
        if us.block == NONE || us.block as u32 == k {
            if !first {
                put(&mut m, "; ")
            }
            first = false
            put_holds(&mut m, uses, &bl[k as usize], k)
            for s in 0..SLOTS as usize {
                if other == 0xFFFF && bl[k as usize].owner[s] != NONE {
                    other = bl[k as usize].owner[s] as usize
                }
            }
            if other == 0xFFFF && bl[k as usize].machines.len() > 0 {
                other = bl[k as usize].machines[0] as usize
            }
        }
    }
    if other == 0xFFFF {
        fail(us.sp, &m)
    }
    var n = msg("")
    put_name(&mut n, &uses[other].name)
    put(&mut n, " is placed first")
    error_note(us.sp, &m.s, uses[other].sp, &n.s)
}
