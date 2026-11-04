// mote: check
// A type given for R: Source needs Source's methods; Silent has none.
trait Source {
    async fn read(&mut self) -> u8
}

struct Silent { b: u8 }

async fn first<R: Source>(r: &mut R) -> u8 { await r.read() }

async fn main() {
    var s = Silent { b: 0 }
    // error@+1: Silent does not implement Source, which 'R' needs: it has no method 'read'
    let b = await first(&mut s)
}
