// mote: check
// Indexing a sequential array is a type error that suggests an index
// array (docs/enums.md §3): its elements differ in size, so the n-th one
// is found by walking, which a program writes as a for loop collecting
// references (test/enums/index_array.mt runs the suggestion).
enum Shape { Circle { r: q<32, 32> }, Rect { w: q<32, 32>, h: q<32, 32> }, Dot }

fn second(shapes: &[Shape..; ..64]) {
    // error@+1: cannot index [Shape..; ..64]: a sequential array's elements differ in size, so it is iterated, not indexed; build an index array of references while iterating (var idx: [&Shape..; ..N] = []; for s in &shapes { idx.push(s) }) and index that
    let s = shapes[1]
}
