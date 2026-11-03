// mote: check
// .block() waits where there is no executor.
async fn read() -> u8 { 1 }

fn sync_read() -> u8 { read().block() }
