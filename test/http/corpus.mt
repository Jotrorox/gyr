// mote: check
// std.http's request reader against a corpus (docs/http.md §8.2): each
// file of corpus/ is the bytes a client sent, read into flash at compile
// time (docs/comptime.md §7) and handed to read_request through a
// std.test.pipe, until the reader says there is no further request. What
// was parsed is printed on UART0, a block per file; then the same file is
// read again a byte at a time and seven bytes at a time, which must give
// the same text. run.sh compares the output with corpus.txt, written by
// hand from RFC 9112.
use fmt
use hal.uart
use std.http
use std.test.pipe

const F01: [u8] = comptime io.read_bytes("corpus/01_get_root.http")
const F02: [u8] = comptime io.read_bytes("corpus/02_get_query.http")
const F03: [u8] = comptime io.read_bytes("corpus/03_browser.http")
const F04: [u8] = comptime io.read_bytes("corpus/04_curl.http")
const F05: [u8] = comptime io.read_bytes("corpus/05_head.http")
const F06: [u8] = comptime io.read_bytes("corpus/06_post_form.http")
const F07: [u8] = comptime io.read_bytes("corpus/07_post_json.http")
const F08: [u8] = comptime io.read_bytes("corpus/08_put.http")
const F09: [u8] = comptime io.read_bytes("corpus/09_delete.http")
const F10: [u8] = comptime io.read_bytes("corpus/10_patch.http")
const F11: [u8] = comptime io.read_bytes("corpus/11_options_star.http")
const F12: [u8] = comptime io.read_bytes("corpus/12_other_method.http")
const F13: [u8] = comptime io.read_bytes("corpus/13_http10.http")
const F14: [u8] = comptime io.read_bytes("corpus/14_http10_keep_alive.http")
const F15: [u8] = comptime io.read_bytes("corpus/15_connection_close.http")
const F16: [u8] = comptime io.read_bytes("corpus/16_connection_list.http")
const F17: [u8] = comptime io.read_bytes("corpus/17_absolute_form.http")
const F18: [u8] = comptime io.read_bytes("corpus/18_leading_crlf.http")
const F19: [u8] = comptime io.read_bytes("corpus/19_header_case_ows.http")
const F20: [u8] = comptime io.read_bytes("corpus/20_pipelined.http")
const F21: [u8] = comptime io.read_bytes("corpus/21_post_then_get.http")
const F22: [u8] = comptime io.read_bytes("corpus/22_percent_and_obs_text.http")
const F23: [u8] = comptime io.read_bytes("corpus/23_bare_lf.http")
const F24: [u8] = comptime io.read_bytes("corpus/24_no_host.http")
const F25: [u8] = comptime io.read_bytes("corpus/25_two_hosts.http")
const F26: [u8] = comptime io.read_bytes("corpus/26_space_before_colon.http")
const F27: [u8] = comptime io.read_bytes("corpus/27_obs_fold.http")
const F28: [u8] = comptime io.read_bytes("corpus/28_no_version.http")
const F29: [u8] = comptime io.read_bytes("corpus/29_http2_preface.http")
const F30: [u8] = comptime io.read_bytes("corpus/30_tls_client_hello.http")
const F31: [u8] = comptime io.read_bytes("corpus/31_chunked_request.http")
const F32: [u8] = comptime io.read_bytes("corpus/32_te_and_cl.http")
const F33: [u8] = comptime io.read_bytes("corpus/33_cl_differ.http")
const F34: [u8] = comptime io.read_bytes("corpus/34_cl_not_a_number.http")
const F35: [u8] = comptime io.read_bytes("corpus/35_truncated_head.http")
const F36: [u8] = comptime io.read_bytes("corpus/36_truncated_body.http")
const F37: [u8] = comptime io.read_bytes("corpus/37_nul_in_header.http")
const F38: [u8] = comptime io.read_bytes("corpus/38_space_in_target.http")
const F39: [u8] = comptime io.read_bytes("corpus/39_head_too_large.http")
const F40: [u8] = comptime io.read_bytes("corpus/40_body_too_large.http")

// A run's text, and the text of the first run to compare it with.
static var FIRST: [u8; 2048] = [0; 2048]
static var AGAIN: [u8; 2048] = [0; 2048]

// Appends s to out[n..], as it is where it is printable and no '%', '"'
// or '\', else as %XX. Returns the new length.
fn esc(out: &mut [u8], at: usize, s: &[u8]) -> usize {
    var n = at
    for c in s {
        if c >= 32 && c < 127 && c != 37 && c != 34 && c != 92 {
            if n < out.len() { out[n] = c }
            n += 1
        } else {
            let hi = c >> 4
            let lo = c & 15
            if n + 2 < out.len() {
                out[n] = 37
                out[n + 1] = if hi < 10 { 48 + hi } else { 55 + hi }
                out[n + 2] = if lo < 10 { 48 + lo } else { 55 + lo }
            }
            n += 3
        }
    }
    n
}

fn text(out: &mut [u8], at: usize, s: &flash [u8]) -> usize {
    var n = at
    for c in s {
        if n < out.len() { out[n] = c }
        n += 1
    }
    n
}

fn method(m: http.Method) -> &flash [u8] {
    match m {
        http.Method.Other => "OTHER",
        http.Method.Invalid => "INVALID",
        _ => http.method_name(m),
    }
}

fn refusal(e: http.Error) -> &flash [u8] {
    match e {
        http.Error.None => "none",
        http.Error.Closed => "closed\n",
        http.Error.Syntax => "refused 400\n",
        http.Error.HeadTooLarge => "refused 431\n",
        http.Error.UriTooLong => "refused 414\n",
        http.Error.BodyTooLarge => "refused 413\n",
        http.Error.Version => "refused 505\n",
        http.Error.Encoding => "refused 501\n",
    }
}

// Reads data's requests, `chunk` bytes a read, and writes what each is
// into out. Returns the text's length.
fn requests(data: &flash [u8], chunk: usize, out: &mut [u8]) -> usize {
    var conn: pipe.Pipe<8> = pipe.new(data, chunk = chunk)
    var buf: [u8; ..512] = []
    var n: usize = 0
    loop {
        let req = http.read_request(&mut conn, &mut buf).block()
        match req.method {
            http.Method.Invalid => {
                n = text(out, n, refusal(req.error))
                break
            }
            _ => {}
        }
        n = text(out, n, method(req.method))
        n = text(out, n, " path=")
        n = esc(out, n, req.path)
        n = text(out, n, " query=")
        n = esc(out, n, req.query)
        n = text(out, n, if req.minor == 0 { " HTTP/1.0" } else { " HTTP/1.1" })
        n = text(out, n, if req.keep_alive { " keep-alive\n" } else { " close\n" })
        var pos: usize = 0
        while let Some(f) = req.headers.at(pos) {
            n = text(out, n, "  ")
            n = esc(out, n, f.name)
            n = text(out, n, "=")
            n = esc(out, n, f.value)
            n = text(out, n, "\n")
            pos = f.next
        }
        if req.content_length > 0 {
            n += fmt.write(&mut out[n..out.len()], "  body {} ", req.content_length).unwrap_or(0)
            n = esc(out, n, req.body)
            n = text(out, n, "\n")
        }
    }
    if n > out.len() { out.len() } else { n }
}

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] { return false }
        i += 1
    }
    true
}

fn send(tx: &mut uart.Tx<115200>, s: &[u8]) {
    for b in s { tx.write(b).block() }
}

fn file(tx: &mut uart.Tx<115200>, name: &flash [u8], data: &flash [u8]) {
    send(tx, "== ")
    send(tx, name)
    send(tx, "\n")
    let n = requests(data, 0, &mut FIRST)
    send(tx, &FIRST[0..n])
    let one = requests(data, 1, &mut AGAIN)
    let by_one = same(&FIRST[0..n], &AGAIN[0..one])
    if !by_one {
        send(tx, "a byte a read:\n")
        send(tx, &AGAIN[0..one])
    }
    let seven = requests(data, 7, &mut AGAIN)
    let by_seven = same(&FIRST[0..n], &AGAIN[0..seven])
    if !by_seven {
        send(tx, "seven bytes a read:\n")
        send(tx, &AGAIN[0..seven])
    }
    if by_one && by_seven { send(tx, "the same 1 and 7 bytes a read\n") }
}

fn main() {
    var tx = uart.tx(GPIO0, baud = 115200)
    file(&mut tx, "01_get_root", &F01)
    file(&mut tx, "02_get_query", &F02)
    file(&mut tx, "03_browser", &F03)
    file(&mut tx, "04_curl", &F04)
    file(&mut tx, "05_head", &F05)
    file(&mut tx, "06_post_form", &F06)
    file(&mut tx, "07_post_json", &F07)
    file(&mut tx, "08_put", &F08)
    file(&mut tx, "09_delete", &F09)
    file(&mut tx, "10_patch", &F10)
    file(&mut tx, "11_options_star", &F11)
    file(&mut tx, "12_other_method", &F12)
    file(&mut tx, "13_http10", &F13)
    file(&mut tx, "14_http10_keep_alive", &F14)
    file(&mut tx, "15_connection_close", &F15)
    file(&mut tx, "16_connection_list", &F16)
    file(&mut tx, "17_absolute_form", &F17)
    file(&mut tx, "18_leading_crlf", &F18)
    file(&mut tx, "19_header_case_ows", &F19)
    file(&mut tx, "20_pipelined", &F20)
    file(&mut tx, "21_post_then_get", &F21)
    file(&mut tx, "22_percent_and_obs_text", &F22)
    file(&mut tx, "23_bare_lf", &F23)
    file(&mut tx, "24_no_host", &F24)
    file(&mut tx, "25_two_hosts", &F25)
    file(&mut tx, "26_space_before_colon", &F26)
    file(&mut tx, "27_obs_fold", &F27)
    file(&mut tx, "28_no_version", &F28)
    file(&mut tx, "29_http2_preface", &F29)
    file(&mut tx, "30_tls_client_hello", &F30)
    file(&mut tx, "31_chunked_request", &F31)
    file(&mut tx, "32_te_and_cl", &F32)
    file(&mut tx, "33_cl_differ", &F33)
    file(&mut tx, "34_cl_not_a_number", &F34)
    file(&mut tx, "35_truncated_head", &F35)
    file(&mut tx, "36_truncated_body", &F36)
    file(&mut tx, "37_nul_in_header", &F37)
    file(&mut tx, "38_space_in_target", &F38)
    file(&mut tx, "39_head_too_large", &F39)
    file(&mut tx, "40_body_too_large", &F40)
    send(&mut tx, "done\n")
    5.ms().spin()   // the UART's FIFO still holds the last 32 bytes
    tx.leak()
}
