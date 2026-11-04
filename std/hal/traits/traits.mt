// The traits drivers are written against (doc.pdf, "Rules for what goes
// into drivers/": "A driver is written against hal.traits, never against a
// part or a host"). Dispatch is static: a type implements a trait by
// having its methods, functions in its module whose first parameter is
// the type (docs/bytes.md §6.1), and each instance of a generic calls the
// methods of its own type.

// A byte source (doc.pdf, "Concurrency": "trait UartRx { async fn
// read(&mut self) -> u8 } is the only signature; a Tier 0 implementation
// completes immediately or waits on a flag"). bytes.Framed reads frames
// from one.
pub trait UartRx {
    async fn read(&mut self) -> u8
}
