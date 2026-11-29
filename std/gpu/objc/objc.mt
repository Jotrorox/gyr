// gpu.objc: the Objective-C runtime as std.gpu's Metal backend calls it
// (docs/gpu.md §10.4), imported from libobjc through the GOT (docs/host.md
// §19). Metal, QuartzCore's CAMetalLayer and Foundation are Objective-C
// classes: an object is reached by sending it a message, objc_msgSend(obj,
// selector, args…), a C function the runtime gives with the type of the
// method it ends in.
//
// Made from
//
//     mote bindgen objc/objc.h objc/runtime.h objc/message.h --abi aarch64
//         -I $SDK/usr/include -D__arm64__ -D__aarch64__ -D__APPLE__ -D__LP64__=1
//         -D__GNUC__=4 -D__MACH__ -D__STDC__=1 -D__OBJC_BOOL_IS_BOOL=1
//         -DTARGET_CPU_ARM64=1 -DTARGET_OS_MAC=1 -DTARGET_OS_OSX=1
//
// (the macOS SDK's headers, the predefined macros clang gives them) and cut
// to what the backend calls, with the decision of gpu.vk (docs/gpu.md §5.2):
// an object, a class and a selector (`id`, `Class`, `SEL`, raw pointers in
// the header) are a `usize`, the same register and the same 8 bytes, so
// that Mote code can keep and pass them. The header declares objc_msgSend
// as `void objc_msgSend(void)` (OBJC_OLD_DISPATCH_PROTOTYPES is 0): it is
// called cast to the method's real type, which in Mote is a declaration of
// that type bound to the symbol by #[link_name("objc_msgSend")] (docs/cabi.md
// §4.1), one for each shape of call the backend makes. On arm64 there is no
// objc_msgSend_stret or _fpret: a struct comes back as the C ABI returns it
// (an HFA of doubles in v0..v3, one over 16 bytes through x8), which the
// AArch64 backend does for an extern call (docs/cabi.md §4.2). A BOOL is
// C's bool on arm64 (__OBJC_BOOL_IS_BOOL); a method that returns one is
// declared to return a u32 and its low byte read, as the callee leaves only
// that byte defined.

// ---- objc/objc.h, objc/runtime.h ---------------------------------------------------

extern "C" {
    pub fn sel_registerName(str: &u8) -> usize
    pub fn objc_getClass(name: &u8) -> usize
}

// ---- the structs Metal's methods take by value (C layout) --------------------------

// CoreGraphics' CGSize: two doubles, an HFA (v0, v1).
pub struct CGSize c {
    pub width: f64,
    pub height: f64,
}

// Metal's MTLClearColor (MTLRenderPass.h): four doubles, an HFA (v0..v3).
pub struct MTLClearColor c {
    pub red: f64,
    pub green: f64,
    pub blue: f64,
    pub alpha: f64,
}

// MTLTypes.h: MTLOrigin and MTLSize are 24 bytes, passed by reference to a
// copy; MTLRegion is both.
pub struct MTLOrigin c {
    pub x: u64,
    pub y: u64,
    pub z: u64,
}

pub struct MTLSize c {
    pub width: u64,
    pub height: u64,
    pub depth: u64,
}

pub struct MTLRegion c {
    pub origin: MTLOrigin,
    pub size: MTLSize,
}

// Foundation's NSRange: 16 bytes, in two x registers.
pub struct NSRange c {
    pub location: u64,
    pub length: u64,
}

// ---- objc_msgSend, by the shape of the call -----------------------------------------

#[link_name("objc_msgSend")]
extern "C" {
    // id, NSUInteger, a pointer: each a usize
    pub fn msg(obj: usize, sel: usize) -> usize
    pub fn msg1(obj: usize, sel: usize, a: usize) -> usize
    pub fn msg2(obj: usize, sel: usize, a: usize, b: usize) -> usize
    pub fn msg3(obj: usize, sel: usize, a: usize, b: usize, c: usize) -> usize
    pub fn msg4(obj: usize, sel: usize, a: usize, b: usize, c: usize, d: usize) -> usize
    // a BOOL result: its low byte
    pub fn msg_bool(obj: usize, sel: usize) -> u32
    pub fn msg1_bool(obj: usize, sel: usize, a: usize) -> u32
    // a double result (CFTimeInterval: GPUStartTime, GPUEndTime)
    pub fn msg_f64(obj: usize, sel: usize) -> f64
    // CGSize both ways (CAMetalLayer's drawableSize)
    pub fn msg_size(obj: usize, sel: usize) -> CGSize
    pub fn msg_set_size(obj: usize, sel: usize, v: CGSize) -> usize
    // MTLClearColor both ways (a colour attachment's clearColor)
    pub fn msg_clear(obj: usize, sel: usize) -> MTLClearColor
    pub fn msg_set_clear(obj: usize, sel: usize, v: MTLClearColor) -> usize
    // dispatchThreadgroups:threadsPerThreadgroup:
    pub fn msg_dispatch(obj: usize, sel: usize, groups: MTLSize, threads: MTLSize) -> usize
    // a double argument (a depth attachment's clearDepth)
    pub fn msg_set_f64(obj: usize, sel: usize, v: f64) -> usize
    // replaceRegion:mipmapLevel:withBytes:bytesPerRow:
    pub fn msg_replace(obj: usize, sel: usize, r: MTLRegion, level: usize, bytes: usize, row: usize) -> usize
    // getBytes:bytesPerRow:fromRegion:mipmapLevel:
    pub fn msg_get_bytes(obj: usize, sel: usize, bytes: usize, row: usize, r: MTLRegion, level: usize) -> usize
    // copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:
    // destinationOffset:destinationBytesPerRow:destinationBytesPerImage: (three on the stack)
    pub fn msg_blit(obj: usize, sel: usize, tex: usize, slice: usize, level: usize, origin: MTLOrigin, size: MTLSize, buf: usize, off: usize, row: usize, image: usize) -> usize
    // resolveCounterRange:
    pub fn msg_range(obj: usize, sel: usize, r: NSRange) -> usize
}

// The selector of a zero-terminated name, as @selector(name) gives it.
pub fn sel(name: &[u8]) -> usize { sel_registerName(&name[0]) }

// The class of a zero-terminated name.
pub fn class(name: &[u8]) -> usize { objc_getClass(&name[0]) }

// [obj release], [obj retain]: an object made by alloc, new or copy is
// the caller's to release (Cocoa's ownership rule).
pub fn release(obj: usize) {
    if obj != 0 {
        let _ = msg(obj, sel("release\0"))
    }
}

pub fn retain(obj: usize) -> usize {
    if obj != 0 {
        let _ = msg(obj, sel("retain\0"))
    }
    obj
}

// [[NAME alloc] init]: a new object of a class, the caller's to release.
pub fn new(name: &[u8]) -> usize {
    let o = msg(class(name), sel("alloc\0"))
    msg(o, sel("init\0"))
}

// An NSString of a zero-terminated UTF-8 string, the caller's to release.
pub fn string(s: usize) -> usize {
    let o = msg(class("NSString\0"), sel("alloc\0"))
    msg1(o, sel("initWithUTF8String:\0"), s)
}

// [NSAutoreleasePool new] and its drain: what an autoreleased object (a
// command buffer, an encoder, a drawable) is released by.
pub fn pool() -> usize { new("NSAutoreleasePool\0") }

pub fn drain(p: usize) {
    let _ = msg(p, sel("drain\0"))
}

pub fn yes(b: u32) -> bool { (b & 0xFF) != 0 }
