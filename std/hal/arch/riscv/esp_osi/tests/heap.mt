// The blob heap's allocator (docs/blob_osi.md §5.1): first fit, sizes and
// offsets in multiples of 8, offsets given plus one, neighbours merged on
// free, a bounded block table, and the counts mote size cannot know.
use std.test
use hal.arch.riscv.esp_osi.objects as o

static var H: o.Heap = o.EMPTY_HEAP

#[test]
fn heap_first_fit_and_alignment() {
    o.heap_init(&mut H, 1000)
    assert(H.size == 1000 && H.n == 1)
    let a = o.alloc(&mut H, 10)     // 16 bytes at 0
    let b = o.alloc(&mut H, 1)      // 8 at 16
    let c = o.alloc(&mut H, 0)      // 8 at 24: malloc(0) is one unit
    assert(a == 1 && b == 17 && c == 25)
    assert(H.used == 32 && H.n == 4)
    assert(o.largest(&H) == 968)
}

#[test]
fn heap_free_merges_neighbours() {
    o.heap_init(&mut H, 256)
    let a = o.alloc(&mut H, 64)
    let b = o.alloc(&mut H, 64)
    let c = o.alloc(&mut H, 64)
    assert(o.free(&mut H, b))
    assert(H.n == 4)                // a, hole, c, rest
    assert(o.free(&mut H, a))       // merges with the hole after it
    assert(H.n == 3 && o.size_of(&H, 0) == 128)
    assert(o.free(&mut H, c))       // merges with both sides
    assert(H.n == 1 && H.used == 0 && o.size_of(&H, 0) == 256)
    assert(H.peak == 192)
}

#[test]
fn heap_reuses_the_first_hole_that_fits() {
    o.heap_init(&mut H, 512)
    let a = o.alloc(&mut H, 32)
    let b = o.alloc(&mut H, 96)
    let c = o.alloc(&mut H, 32)
    assert(o.free(&mut H, a) && o.free(&mut H, b))
    // a and b merged into one hole of 128 at 0: 100 fits there
    assert(o.alloc(&mut H, 100) == 1)
    assert(c == 129)
}

#[test]
fn heap_refuses_what_does_not_fit() {
    o.heap_init(&mut H, 128)
    assert(o.alloc(&mut H, 129) == 0)
    assert(o.alloc(&mut H, 128) == 1)
    assert(o.alloc(&mut H, 1) == 0)
    assert(H.fails == 2)
    assert(o.free(&mut H, 0))          // free(NULL)
    assert(!o.free(&mut H, 9))         // no block starts at 8
    assert(o.free(&mut H, 1))
    assert(!o.free(&mut H, 1))         // twice
}

#[test]
fn heap_table_full_gives_the_whole_block() {
    // room for the table's blocks and 104 units more
    let units = o.HEAP_BLOCKS as u32 + 104
    o.heap_init(&mut H, 8 * units)
    var i: usize = 0
    while i < o.HEAP_BLOCKS - 1 {
        assert(o.alloc(&mut H, 8) != 0)
        i += 1
    }
    assert(H.n == o.HEAP_BLOCKS)
    // no entry left to split with: the rest, 8 * 105 bytes, as one block
    let last = o.alloc(&mut H, 8)
    assert(last == 8 * (o.HEAP_BLOCKS as u32 - 1) + 1)
    assert(H.used == 8 * units && o.alloc(&mut H, 8) == 0)
}
