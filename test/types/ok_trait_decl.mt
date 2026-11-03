// mote: check
// Traits declare signatures and may give default bodies.
trait SpiBus {
    async fn transfer(&mut self, out: u8) -> u8
    async fn write(&mut self, data: &[u8]) {
        for b in data { await self.transfer(b) }
    }
}
