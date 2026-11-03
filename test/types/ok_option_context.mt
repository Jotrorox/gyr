// mote: check
// None, Some, Ok and Err take their type from context.
enum E { Bad, Worse }

fn f() -> Option<u8> { None }
fn g(x: u8) -> Result<(), E> {
    var last: Option<u8> = None
    last = Some(x)
    if x == 0 { return Err(E.Worse) }
    Ok(())
}
