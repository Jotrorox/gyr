// mote: check
// A place of type T passed for a parameter of type &T is borrowed, as the
// receiver of a method call is (docs/exec.md §2): doc.pdf's
// pcint.enable(btn) keeps the affine btn, used again afterwards.
affine struct Pin { bit: u8 }

fn mask(p: &Pin) -> u8 { 1 << (p.bit & 7) }

fn release(p: Pin) -> u8 {
    let Pin { bit } = p
    bit
}

fn main() {
    let p = Pin { bit: 2 }
    let a = mask(p)
    let b = mask(p)
    let c = release(p)
}
