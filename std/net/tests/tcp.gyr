// TCP (RFC 9293; docs/net.md §8): the handshake both ways, data both
// ways, the receive window closing and reopening, the peer's window and
// the persist timer, retransmission with its backoff, duplicate and
// out-of-order segments, the delayed ACK's timing, Nagle, the MSS.
//
// [memory] net here is rx = tx = 256 bytes, so this host's window and
// the MSS it asks for are 256. The peer is 10.0.0.1, port 40000, with an
// initial sequence number of 1000 and a window of 1000.
use std.test
use std.test.net as mock
use net

const PP: u16 = 40000
const NONE: [u8; 0] = []

// The stack's initial sequence number, from its SYN.
static var ISS: u32 = 0

static var BUF: [u8; 600] = [0; 600]

// 600 bytes that say where they are.
fn pattern() {
    var i: usize = 0
    while i < 600 {
        BUF[i] = (i % 251) as u8
        i += 1
    }
}

// A connection from the peer's port pport to the listener, accepted: the
// three segments at `now`.
fn accept_one(dev: &mut mock.MockNet<DEV>, l: &mut net.TcpListener, pport: u16, now: u32)
    -> net.TcpStream {
    tcp_from(PEER, pport, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, now)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_ack() == 1001)
    ISS = t_seq()
    tcp(pport, 80, 1001, ISS +% 1, ACK, 1000, &NONE)
    feed(dev, now)
    assert(quiet(dev))
    l.try_accept().unwrap()
}

#[test]
fn tcp_handshake_as_server() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    assert(l.try_accept().is_none())
    // SYN: sequence number 1000, MSS 1460
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 10)
    // SYN, ACK: acknowledges 1001, from port 80, with this host's window
    // and the MSS option (kind 2, length 4) saying 256
    sent_tcp(dev)
    assert(t_sport() == 80 && t_dport() == PP)
    assert(t_flags() == SYN | ACK && t_ack() == 1001 && t_wnd() == 256)
    assert(t_hlen() == 24 && t_len() == 0)
    assert(F[54] == 2 && F[55] == 4 && f16(56) == 256)
    let iss = t_seq()
    assert(quiet(dev))
    // not a connection for accept until the handshake's third segment
    assert(l.try_accept().is_none())
    tcp(PP, 80, 1001, iss +% 1, ACK, 1000, &NONE)
    feed(dev, 20)
    assert(quiet(dev))
    match l.try_accept() {
        Some(s) => {
            assert(s.state() == net.ESTABLISHED && s.established())
            assert(s.peer_addr() == PEER && s.peer_port() == PP && s.local_port() == 80)
            s.abort()
        }
        None => assert(false),
    }
    assert(l.try_accept().is_none())
}

#[test]
fn tcp_syn_ack_is_retransmitted() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    let iss = t_seq()
    // after the initial timeout of 1 s (RFC 6298 §2.1), then 2 s later
    tick(dev, 999)
    assert(quiet(dev))
    tick(dev, 1000)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_seq() == iss && t_ack() == 1001)
    tick(dev, 2999)
    assert(quiet(dev))
    tick(dev, 3000)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_seq() == iss)
    // the peer's SYN again is answered at once
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 3500)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_seq() == iss)
    tcp(PP, 80, 1001, iss +% 1, ACK, 1000, &NONE)
    feed(dev, 3600)
    assert(l.try_accept().is_some())
}

#[test]
fn tcp_handshake_as_client() {
    let dev = device()
    start(dev)
    var s = net.try_connect(PEER, 7).unwrap()
    assert(s.state() == net.SYN_SENT && !s.established())
    tick(dev, 10)
    // SYN: no ACK, the acknowledgment field zero, the MSS option, from a
    // port of the dynamic range
    sent_tcp(dev)
    assert(t_flags() == SYN && t_ack() == 0 && t_dport() == 7 && t_sport() >= 49152)
    assert(t_hlen() == 24 && F[54] == 2 && F[55] == 4 && f16(56) == 256 && t_wnd() == 256)
    let iss = t_seq()
    let port = t_sport()
    assert(s.try_write("x") == Err(net.Error.Again))
    // SYN, ACK from the peer; this end's ACK follows at once
    tcp_from(PEER, 7, port, 5000, iss +% 1, SYN | ACK, 1000, 1460, &NONE)
    feed(dev, 20)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_seq() == iss +% 1 && t_ack() == 5001 && t_len() == 0)
    assert(s.state() == net.ESTABLISHED)
    assert(quiet(dev))
    s.abort()
}

#[test]
fn tcp_connect_refused() {
    let dev = device()
    start(dev)
    var s = net.try_connect(PEER, 7).unwrap()
    tick(dev, 10)
    sent_tcp(dev)
    let iss = t_seq()
    let port = t_sport()
    // a reset that acknowledges something else is not this SYN's answer
    tcp(7, port, 0, iss +% 5, RST | ACK, 0, &NONE)
    feed(dev, 20)
    assert(s.state() == net.SYN_SENT)
    // one without an ACK is not either (RFC 9293 §3.10.7.3)
    tcp(7, port, 0, 0, RST, 0, &NONE)
    feed(dev, 20)
    assert(s.state() == net.SYN_SENT)
    // the port is closed: RST, ACK of the SYN
    tcp(7, port, 0, iss +% 1, RST | ACK, 0, &NONE)
    feed(dev, 20)
    assert(s.state() == net.CLOSED)
    assert(s.try_read(&mut BUF) == Err(net.Error.Refused))
    assert(s.try_write("x") == Err(net.Error.Refused))
    assert(quiet(dev))
    s.close()
    assert(net.in_use() == 0)
}

#[test]
fn tcp_connect_times_out() {
    let dev = device()
    start(dev)
    var s = net.try_connect(PEER, 7).unwrap()
    tick(dev, 0)
    sent_tcp(dev)
    let iss = t_seq()
    // the SYN again after 1, 2, 4, 8 and 16 s: at 1, 3, 7, 15 and 31 s
    var at: u32 = 0
    var rto: u32 = 1000
    var k: u8 = 0
    while k < 5 {
        at += rto
        tick(dev, at - 1)
        assert(quiet(dev))
        tick(dev, at)
        sent_tcp(dev)
        assert(t_flags() == SYN && t_seq() == iss)
        rto = rto * 2
        k += 1
    }
    // and given up 32 s after the last
    tick(dev, at + rto - 1)
    assert(s.state() == net.SYN_SENT)
    tick(dev, at + rto)
    assert(s.state() == net.CLOSED)
    assert(s.try_read(&mut BUF) == Err(net.Error.Timeout))
    assert(quiet(dev))
    s.close()
}

#[test]
fn tcp_simultaneous_open() {
    let dev = device()
    start(dev)
    var s = net.try_connect(PEER, 7).unwrap()
    tick(dev, 10)
    sent_tcp(dev)
    let iss = t_seq()
    let port = t_sport()
    // the peer's own SYN crosses this one (RFC 9293 §3.5, figure 8):
    // SYN-RECEIVED, and the SYN goes again with an ACK
    tcp_from(PEER, 7, port, 5000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 20)
    assert(s.state() == net.SYN_RCVD)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_seq() == iss && t_ack() == 5001)
    // the peer's SYN, ACK
    tcp_from(PEER, 7, port, 5000, iss +% 1, SYN | ACK, 1000, 1460, &NONE)
    feed(dev, 30)
    tcp(7, port, 5001, iss +% 1, ACK, 1000, &NONE)
    feed(dev, 30)
    assert(s.state() == net.ESTABLISHED)
    s.abort()
}

#[test]
fn tcp_data_both_ways() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    assert(s.try_read(&mut BUF) == Err(net.Error.Again))
    // in: "GET /" at 1001
    tcp(PP, 80, 1001, ISS +% 1, ACK | PSH, 1000, "GET /")
    feed(dev, 100)
    assert(s.readable() == 5)
    assert(s.try_read(&mut BUF) == Ok(5))
    assert(same(&BUF[0..5], "GET /"))
    assert(s.try_read(&mut BUF) == Err(net.Error.Again))
    // out: "200 OK" at ISS + 1, which carries the acknowledgment of 1006
    // (so no ACK of its own went out) and PSH, being all there is
    assert(quiet(dev))
    assert(s.try_write("200 OK") == Ok(6))
    tick(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == ACK | PSH && t_seq() == ISS +% 1 && t_ack() == 1006)
    assert(t_hlen() == 20 && t_data("200 OK"))
    assert(quiet(dev))
    assert(s.writable() == 250)
    // acknowledged: the buffer is free again
    tcp(PP, 80, 1006, ISS +% 7, ACK, 1000, &NONE)
    feed(dev, 120)
    assert(s.writable() == 256)
    assert(quiet(dev))
    s.abort()
}

#[test]
fn tcp_receive_window_closes_and_reopens() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    pattern()
    // 128 bytes: half the window left, said by the delayed ACK
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, &BUF[0..128])
    feed(dev, 100)
    assert(quiet(dev))
    // 128 more: the second segment is acknowledged at once, window 0
    tcp(PP, 80, 1129, ISS +% 1, ACK, 1000, &BUF[128..256])
    feed(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1257 && t_wnd() == 0)
    // a byte into the closed window (the peer's probe) is not taken,
    // and answered with the same ACK
    tcp(PP, 80, 1257, ISS +% 1, ACK, 1000, &BUF[256..257])
    feed(dev, 500)
    sent_tcp(dev)
    assert(t_ack() == 1257 && t_wnd() == 0)
    assert(s.readable() == 256)
    // reading 100 bytes opens less than a segment's worth (half the
    // buffer, 128): not worth telling (RFC 1122 §4.2.3.3)
    assert(s.try_read(&mut BUF[300..400]) == Ok(100))
    tick(dev, 510)
    assert(quiet(dev))
    // 28 more make it 128: the window update
    assert(s.try_read(&mut BUF[400..428]) == Ok(28))
    tick(dev, 520)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1257 && t_wnd() == 128 && t_len() == 0)
    assert(quiet(dev))
    // what was read is what was sent, in order
    assert(same(&BUF[300..428], &BUF[0..128]))
    // and the peer's next 128 bytes fit
    tcp(PP, 80, 1257, ISS +% 1, ACK, 1000, &BUF[0..128])
    feed(dev, 530)
    assert(s.readable() == 256)
    s.abort()
}

#[test]
fn tcp_peer_window_and_persist() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    pattern()
    // the peer's window is 100: of 256 bytes written, 100 go
    tcp(PP, 80, 1001, ISS +% 1, ACK, 100, &NONE)
    feed(dev, 10)
    assert(s.try_write(&BUF[0..300]) == Ok(256))     // the send buffer's size
    assert(s.try_write(&BUF[0..1]) == Err(net.Error.Again))
    tick(dev, 20)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 1 && t_len() == 100 && t_data(&BUF[0..100]))
    assert(quiet(dev))
    // acknowledged, and the window shut
    tcp(PP, 80, 1001, ISS +% 101, ACK, 0, &NONE)
    feed(dev, 30)
    assert(quiet(dev))
    assert(s.writable() == 100)
    // the persist timer: one byte past the window after the timeout (the
    // handshake's round trip of 0 ms makes it the minimum, 200 ms), and
    // again after twice as long
    tick(dev, 229)
    assert(quiet(dev))
    tick(dev, 230)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 101 && t_len() == 1 && F[54] == 100)
    tcp(PP, 80, 1001, ISS +% 101, ACK, 0, &NONE)     // still shut, the byte not taken
    feed(dev, 240)
    tick(dev, 629)
    assert(quiet(dev))
    tick(dev, 630)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 101 && t_len() == 1)
    // the window opens: the rest goes at once, 156 bytes
    tcp(PP, 80, 1001, ISS +% 101, ACK, 500, &NONE)
    feed(dev, 700)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 101 && t_len() == 156 && t_data(&BUF[100..256]))
    assert(t_flags() == ACK | PSH)
    tcp(PP, 80, 1001, ISS +% 257, ACK, 500, &NONE)
    feed(dev, 710)
    assert(s.writable() == 256)
    s.abort()
}

#[test]
fn tcp_retransmits_with_backoff() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    assert(s.try_write("hello") == Ok(5))
    tick(dev, 1000)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 1 && t_data("hello"))
    // lost. The timeout is the minimum, 200 ms (the handshake's round
    // trip was measured as 0), and doubles: again at +200, +600, +1400
    var at: u32 = 1000
    var rto: u32 = 200
    var k: u8 = 0
    while k < 3 {
        at += rto
        tick(dev, at - 1)
        assert(quiet(dev))
        tick(dev, at)
        sent_tcp(dev)
        assert(t_seq() == ISS +% 1 && t_data("hello") && t_flags() == ACK | PSH)
        assert(quiet(dev))
        rto = rto * 2
        k += 1
    }
    // acknowledged at last: nothing more goes, and the next segment's
    // timeout starts at the minimum again
    tcp(PP, 80, 1001, ISS +% 6, ACK, 1000, &NONE)
    feed(dev, at + 10)
    tick(dev, at + 5000)
    assert(quiet(dev))
    assert(s.try_write("again") == Ok(5))
    tick(dev, 10_000)
    sent_tcp(dev)
    tick(dev, 10_199)
    assert(quiet(dev))
    tick(dev, 10_200)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 6 && t_data("again"))
    s.abort()
}

#[test]
fn tcp_gives_up_after_eight_retransmissions() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    assert(s.try_write("hello") == Ok(5))
    tick(dev, 0)
    sent_tcp(dev)
    // 200 ms doubling: 0.2, 0.4, … 25.6 s, eight retransmissions; the
    // ninth timeout (51.2 s later) ends the connection
    var at: u32 = 0
    var rto: u32 = 200
    var k: u8 = 0
    while k < 8 {
        at += rto
        tick(dev, at)
        sent_tcp(dev)
        assert(t_seq() == ISS +% 1 && t_data("hello"))
        rto = rto * 2
        k += 1
    }
    assert(rto == 51_200)
    tick(dev, at + rto - 1)
    assert(quiet(dev) && s.state() == net.ESTABLISHED)
    tick(dev, at + rto)
    assert(quiet(dev) && s.state() == net.CLOSED)
    assert(s.try_write("x") == Err(net.Error.Timeout))
    assert(s.try_read(&mut BUF) == Err(net.Error.Timeout))
    s.close()
    assert(net.in_use() == 0)
}

#[test]
fn tcp_round_trip_sets_the_timeout() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    // a handshake that takes 300 ms: SRTT 300, RTTVAR 150, so the
    // timeout is 300 + 4 x 150 = 900 ms (RFC 6298 §2.2)
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    ISS = t_seq()
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, &NONE)
    feed(dev, 300)
    var s = l.try_accept().unwrap()
    assert(s.try_write("hello") == Ok(5))
    tick(dev, 1000)
    sent_tcp(dev)
    tick(dev, 1899)
    assert(quiet(dev))
    tick(dev, 1900)
    sent_tcp(dev)
    assert(t_data("hello"))
    s.abort()
}

#[test]
fn tcp_duplicate_segments() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, "abcdef")
    feed(dev, 100)
    assert(quiet(dev))                      // its ACK is delayed
    // the same segment again: not taken twice, and acknowledged at once
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, "abcdef")
    feed(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1007 && t_len() == 0)
    assert(s.readable() == 6)
    // one that starts inside what was received and goes on: only the
    // new part ("gh") is taken
    tcp(PP, 80, 1004, ISS +% 1, ACK, 1000, "defgh")
    feed(dev, 120)
    assert(s.try_read(&mut BUF) == Ok(8))
    assert(same(&BUF[0..8], "abcdefgh"))
    s.abort()
}

#[test]
fn tcp_out_of_order_segments() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    // "def" arrives before "abc": it is not kept, and an ACK says at
    // once what is still expected (1001)
    tcp(PP, 80, 1004, ISS +% 1, ACK, 1000, "def")
    feed(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1001 && t_len() == 0)
    assert(s.readable() == 0)
    // "abc", then the peer's retransmission of "def"
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, "abc")
    feed(dev, 110)
    tcp(PP, 80, 1004, ISS +% 1, ACK, 1000, "def")
    feed(dev, 120)
    sent_tcp(dev)
    assert(t_ack() == 1007)
    assert(s.try_read(&mut BUF) == Ok(6))
    assert(same(&BUF[0..6], "abcdef"))
    // a segment far outside the window is answered with an ACK and dropped
    tcp(PP, 80, 9000, ISS +% 1, ACK, 1000, "zzz")
    feed(dev, 200)
    sent_tcp(dev)
    assert(t_ack() == 1007 && s.readable() == 0)
    s.abort()
}

#[test]
fn tcp_ack_of_a_segment_ahead_still_counts() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    assert(s.try_write("hello") == Ok(5))
    tick(dev, 10)
    sent_tcp(dev)
    // the peer lost a segment of its own, so its next one is ahead of
    // what is expected; the acknowledgment it carries is still good
    tcp(PP, 80, 1004, ISS +% 6, ACK, 1000, "def")
    feed(dev, 20)
    sent_tcp(dev)
    assert(t_ack() == 1001)
    assert(s.writable() == 256)                  // "hello" was acknowledged
    tick(dev, 5000)
    assert(quiet(dev))                      // and is not sent again
    s.abort()
}

#[test]
fn tcp_delayed_ack() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    // one segment: its ACK waits 40 ms for data to ride on
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, "abc")
    feed(dev, 1000)
    assert(quiet(dev))
    tick(dev, 1039)
    assert(quiet(dev))
    tick(dev, 1040)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1004 && t_len() == 0)
    tick(dev, 2000)
    assert(quiet(dev))
    // two segments: the second is acknowledged at once (RFC 1122 §4.2.3.2)
    tcp(PP, 80, 1004, ISS +% 1, ACK, 1000, "def")
    feed(dev, 2000)
    assert(quiet(dev))
    tcp(PP, 80, 1007, ISS +% 1, ACK, 1000, "ghi")
    feed(dev, 2010)
    sent_tcp(dev)
    assert(t_ack() == 1010)
    tick(dev, 2100)
    assert(quiet(dev))                      // and no second ACK at 2040
    // data written before the delay is over carries the ACK
    tcp(PP, 80, 1010, ISS +% 1, ACK, 1000, "jkl")
    feed(dev, 3000)
    assert(s.try_write("ok") == Ok(2))
    tick(dev, 3010)
    sent_tcp(dev)
    assert(t_ack() == 1013 && t_data("ok"))
    tick(dev, 3100)
    assert(quiet(dev))
    s.abort()
}

#[test]
fn tcp_nagle_is_off_unless_asked_for() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    // off: every write goes at once, however small
    assert(s.try_write("a") == Ok(1))
    tick(dev, 10)
    sent_tcp(dev)
    assert(t_data("a"))
    assert(s.try_write("b") == Ok(1))
    tick(dev, 20)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 2 && t_data("b"))
    // on (RFC 896): "c" and "d" wait while "a" and "b" are unacknowledged
    s.set_nagle(true)
    assert(s.try_write("c") == Ok(1))
    tick(dev, 30)
    assert(s.try_write("d") == Ok(1))
    tick(dev, 40)
    assert(quiet(dev))
    // and go together when the acknowledgment comes
    tcp(PP, 80, 1001, ISS +% 3, ACK, 1000, &NONE)
    feed(dev, 50)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 3 && t_data("cd"))
    s.abort()
}

#[test]
fn tcp_segments_follow_the_peers_mss() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    // a peer that asks for 100 bytes a segment
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 100, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    ISS = t_seq()
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, &NONE)
    feed(dev, 0)
    var s = l.try_accept().unwrap()
    pattern()
    assert(s.try_write(&BUF[0..256]) == Ok(256))
    tick(dev, 10)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 1 && t_len() == 100 && t_flags() == ACK)
    sent_tcp(dev)
    assert(t_seq() == ISS +% 101 && t_len() == 100 && t_data(&BUF[100..200]))
    sent_tcp(dev)
    assert(t_seq() == ISS +% 201 && t_len() == 56 && t_flags() == ACK | PSH)
    assert(quiet(dev))
    s.abort()
}

#[test]
fn tcp_peer_without_mss_gets_536() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    // no option: 536 is assumed (RFC 9293 §3.7.1), which here is cut to
    // the send buffer, 256, so one segment carries it all
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 0, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    ISS = t_seq()
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, &NONE)
    feed(dev, 0)
    var s = l.try_accept().unwrap()
    pattern()
    assert(s.try_write(&BUF[0..256]) == Ok(256))
    tick(dev, 10)
    sent_tcp(dev)
    assert(t_len() == 256)
    s.abort()
}

#[test]
fn tcp_ring_wraps() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    var s = accept_one(dev, &mut l, PP, 0)
    pattern()
    // 600 bytes each way in pieces of 100 through the 256-byte rings
    var k: u32 = 0
    while k < 6 {
        let lo = (k * 100) as usize
        tcp(PP, 80, 1001 + k * 100, ISS +% 1 +% k * 100, ACK, 1000, &BUF[lo..lo + 100])
        feed(dev, 1000 + k * 100)
        var got: [u8; 100] = [0; 100]
        assert(s.try_read(&mut got) == Ok(100))
        assert(same(&got, &BUF[lo..lo + 100]))
        assert(s.try_write(&BUF[lo..lo + 100]) == Ok(100))
        tick(dev, 1001 + k * 100)
        sent_tcp(dev)
        assert(t_seq() == ISS +% 1 +% k * 100 && t_ack() == 1101 + k * 100)
        assert(t_data(&BUF[lo..lo + 100]))
        assert(quiet(dev))
        tcp(PP, 80, 1101 + k * 100, ISS +% 101 +% k * 100, ACK, 1000, &NONE)
        feed(dev, 1002 + k * 100)
        k += 1
    }
    s.abort()
}
