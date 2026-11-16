// mote: ir --after lower --verify
// A constant that names a variant without payload is a pattern, as the
// variant is: the tag's test (get_tag, eq), alone or inside a tuple
// (docs/ir.md §4). std.http's Get and Post are such constants, so that
// `match (req.method, req.path) { (Get, "/") => … }` is the router.
enum Method { Get, Post, Other }

const Get: Method = Method.Get
const Post: Method = Method.Post

fn route(m: Method, path: &[u8]) -> u8 {
    match (m, path) {
        (Get, "/") => 1,
        (Post, _) => 2,
        _ => 0,
    }
}

fn is_get(m: Method) -> bool {
    match m {
        Get => true,
        _ => false,
    }
}
