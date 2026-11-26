// mote: check --target rp2040
// A part's pinned stack is at most 65535 bytes, its tops u16 offsets
// (docs/stacks.md §11.1); a host's may be larger (test/uring/echo's holds
// 10 000 connections). mote.toml names no part, so the refusal is the
// stack pass's, at mote.toml's line.
#[pool(dynamic, stack = conns)]
async fn conn(k: u8) {}

async fn main() {
    match spawn conn(1) {
        Ok(_) => {}
        Err(_) => {}
    }
}
