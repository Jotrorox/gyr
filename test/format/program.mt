// mote: fmt -o -
// A program block is laid out verbatim, header lines and body as written,
// comments and all (docs/program.md §2); only what is around it moves.
fn  before( )  {  }
program ws2812 {
    clock 8.mhz()          // one cycle = 125 ns
    out   data: 1 pin
    in  tx: u32 shift left 24
    loop {
        let b = tx.next()   // 1
          data = 1
        wait 2
    }
}
const  AFTER: u8 = 1
