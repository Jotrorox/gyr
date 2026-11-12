// mote: check
// Pool's third argument is the flag gen and nothing else (docs/bytes.md
// §5.2).
struct Node { key: i16 }
const WIDE: bool = true
// error@+1: Pool's third argument is the flag gen, as in Pool(Node, 64, gen)
static pool: Pool(Node, 8, WIDE) = Pool.new()
