// mote: check
// A method call on a value of a generic type R: Trait has the trait's
// signature, self a reference to R (docs/bytes.md §6.1); the call checks
// that the type given for R has each method the trait declares without
// a default. Dispatch is static: each instance calls its own type's.
trait Source {
    async fn read(&mut self) -> u8
}

struct Fixed { b: u8 }

async fn read(f: &mut Fixed) -> u8 { f.b }

async fn sum2<R: Source>(r: &mut R) -> u16 {
    let a = await r.read()
    let b = await r.read()
    a as u16 + b as u16
}

async fn main() {
    var f = Fixed { b: 3 }
    let s = await sum2(&mut f)
}
