// TCP's closing states and resets (RFC 9293 §3.6, §3.10.7.4, RFC 5961;
// the state table of docs/net.md §8): a FIN and a RST in every state the
// stack has, simultaneous close, TIME-WAIT, a listener at its limit, and
// the resets the stack sends.
use std.test
use std.test.net as mock
use net

// An accepted connection whose peer is at 1001 and this end at ISS + 1.
fn opened(dev: &mut mock.MockNet<DEV>) -> net.TcpStream {
    start(dev)
    var l = net.listen(80, 4).unwrap()
    accept_one(dev, &mut l, PP, 0)
}

// The peer's reset at exactly the next sequence number expected ends the
// connection in the state it is in: nothing is sent, the handle says
// Reset, and closing it frees the slot.
fn reset_ends_it(dev: &mut mock.MockNet<DEV>, s: net.TcpStream, seq: u32, now: u32) {
    tcp(PP, 80, seq, 0, RST, 0, &NONE)
    feed(dev, now)
    assert(quiet(dev))
    var h = s
    assert(h.state() == net.CLOSED)
    assert(h.try_read(&mut BUF) == Err(net.Error.Reset))
    assert(h.try_write("x") == Err(net.Error.Reset))
    h.close()
    assert(net.in_use() == 0)
}

#[test]
fn tcp_passive_close() {
    let dev = device()
    var s = opened(dev)
    // ESTABLISHED: the peer's FIN is acknowledged at once; CLOSE-WAIT
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1002 && t_seq() == ISS +% 1)
    assert(s.state() == net.CLOSE_WAIT)
    assert(s.try_read(&mut BUF) == Ok(0))            // the end of the peer's data
    // this end may still send
    assert(s.try_write("bye") == Ok(3))
    tick(dev, 110)
    sent_tcp(dev)
    assert(t_data("bye"))
    tcp(PP, 80, 1002, ISS +% 4, ACK, 1000, &NONE)
    feed(dev, 120)
    // its FIN: LAST-ACK
    s.shutdown()
    tick(dev, 130)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK && t_seq() == ISS +% 4 && t_ack() == 1002 && t_len() == 0)
    assert(s.state() == net.LAST_ACK)
    assert(s.try_write("x") == Err(net.Error.Closed))
    // acknowledged: CLOSED, with no TIME-WAIT on this side
    tcp(PP, 80, 1002, ISS +% 5, ACK, 1000, &NONE)
    feed(dev, 140)
    assert(quiet(dev))
    assert(s.state() == net.CLOSED)
    assert(s.try_read(&mut BUF) == Ok(0))
    s.close()
    assert(net.in_use() == 0)
}

#[test]
fn tcp_active_close() {
    let dev = device()
    var s = opened(dev)
    // this end's FIN: FIN-WAIT-1
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK && t_seq() == ISS +% 1 && t_ack() == 1001)
    assert(s.state() == net.FIN_WAIT_1)
    assert(s.try_write("x") == Err(net.Error.Closed))
    // acknowledged: FIN-WAIT-2, where the peer may go on sending
    tcp(PP, 80, 1001, ISS +% 2, ACK, 1000, &NONE)
    feed(dev, 110)
    assert(s.state() == net.FIN_WAIT_2)
    tcp(PP, 80, 1001, ISS +% 2, ACK, 1000, "late")
    feed(dev, 120)
    assert(s.try_read(&mut BUF) == Ok(4))
    // the peer's FIN: acknowledged, TIME-WAIT
    tcp(PP, 80, 1005, ISS +% 2, FIN | ACK, 1000, &NONE)
    feed(dev, 1000)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1006 && t_seq() == ISS +% 2)
    assert(s.state() == net.TIME_WAIT)
    assert(s.try_read(&mut BUF) == Ok(0))
    // the FIN again (this end's ACK was lost): acknowledged again, and
    // the 10 s of TIME-WAIT start again
    tcp(PP, 80, 1005, ISS +% 2, FIN | ACK, 1000, &NONE)
    feed(dev, 6000)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1006)
    tick(dev, 15_999)
    assert(s.state() == net.TIME_WAIT)
    tick(dev, 16_000)
    assert(s.state() == net.CLOSED && quiet(dev))
    s.close()
    assert(net.in_use() == 0)
}

#[test]
fn tcp_fin_wait_1_fin_and_ack_together() {
    let dev = device()
    var s = opened(dev)
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    // the peer's FIN that also acknowledges this end's: TIME-WAIT at once
    tcp(PP, 80, 1001, ISS +% 2, FIN | ACK, 1000, &NONE)
    feed(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1002)
    assert(s.state() == net.TIME_WAIT)
    tick(dev, 10_110)
    assert(s.state() == net.CLOSED)
    s.close()
}

#[test]
fn tcp_simultaneous_close() {
    let dev = device()
    var s = opened(dev)
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK && t_seq() == ISS +% 1)
    // the peer's FIN crossed this one: it does not acknowledge it
    // (RFC 9293 §3.6, figure 13). CLOSING, and its FIN is acknowledged
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1002 && t_seq() == ISS +% 2)
    assert(s.state() == net.CLOSING)
    // the peer's ACK of this end's FIN: TIME-WAIT, then CLOSED
    tcp(PP, 80, 1002, ISS +% 2, ACK, 1000, &NONE)
    feed(dev, 120)
    assert(quiet(dev))
    assert(s.state() == net.TIME_WAIT)
    tick(dev, 10_119)
    assert(s.state() == net.TIME_WAIT)
    tick(dev, 10_120)
    assert(s.state() == net.CLOSED)
    s.close()
    assert(net.in_use() == 0)
}

#[test]
fn tcp_fin_is_retransmitted() {
    let dev = device()
    var s = opened(dev)
    assert(s.try_write("bye") == Ok(3))
    s.shutdown()
    tick(dev, 1000)
    // the data and the FIN in one segment
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK | PSH && t_seq() == ISS +% 1 && t_data("bye"))
    assert(quiet(dev))
    // lost: both again after 200 ms
    tick(dev, 1200)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK | PSH && t_seq() == ISS +% 1 && t_data("bye"))
    // the data is acknowledged, the FIN is not: the FIN alone goes again
    tcp(PP, 80, 1001, ISS +% 4, ACK, 1000, &NONE)
    feed(dev, 1300)
    assert(s.state() == net.FIN_WAIT_1)
    tick(dev, 1499)
    assert(quiet(dev))
    tick(dev, 1500)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK && t_seq() == ISS +% 4 && t_len() == 0)
    tcp(PP, 80, 1001, ISS +% 5, ACK, 1000, &NONE)
    feed(dev, 1600)
    assert(s.state() == net.FIN_WAIT_2)
    tick(dev, 30_000)
    assert(quiet(dev))
    s.abort()
}

#[test]
fn tcp_fin_with_data() {
    let dev = device()
    var s = opened(dev)
    // data and the FIN in one segment: both taken, both acknowledged
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK | PSH, 1000, "last")
    feed(dev, 100)
    sent_tcp(dev)
    assert(t_ack() == 1006)
    assert(s.state() == net.CLOSE_WAIT)
    assert(s.try_read(&mut BUF) == Ok(4))
    assert(s.try_read(&mut BUF) == Ok(0))
    // the FIN again is a duplicate: acknowledged, nothing changes
    tcp(PP, 80, 1005, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 200)
    sent_tcp(dev)
    assert(t_ack() == 1006 && s.state() == net.CLOSE_WAIT)
    s.close()
    tick(dev, 210)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK)
    tcp(PP, 80, 1006, ISS +% 2, ACK, 1000, &NONE)
    feed(dev, 220)
    assert(net.in_use() == 0)
}

#[test]
fn tcp_fin_in_syn_received() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    ISS = t_seq()
    // the handshake's ACK with a FIN on it: established, and CLOSE-WAIT
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 10)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1002)
    var s = l.try_accept().unwrap()
    assert(s.state() == net.CLOSE_WAIT)
    assert(s.try_read(&mut BUF) == Ok(0))
    s.abort()
}

#[test]
fn tcp_reset_in_syn_received() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    tcp_from(PEER, PP, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    ISS = t_seq()
    assert(net.in_use() == 1)
    tcp(PP, 80, 1001, 0, RST, 0, &NONE)
    feed(dev, 10)
    assert(quiet(dev) && net.in_use() == 0)
    // the connection is forgotten: the handshake's ACK is answered with
    // a reset whose sequence number is the acknowledgment's
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, &NONE)
    feed(dev, 20)
    sent_tcp(dev)
    assert(t_flags() == RST && t_seq() == ISS +% 1)
    assert(l.try_accept().is_none())
}

#[test]
fn tcp_reset_in_established() {
    let dev = device()
    let s = opened(dev)
    reset_ends_it(dev, s, 1001, 100)
}

#[test]
fn tcp_reset_in_fin_wait_1() {
    let dev = device()
    var s = opened(dev)
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    assert(s.state() == net.FIN_WAIT_1)
    reset_ends_it(dev, s, 1001, 110)
}

#[test]
fn tcp_reset_in_fin_wait_2() {
    let dev = device()
    var s = opened(dev)
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    tcp(PP, 80, 1001, ISS +% 2, ACK, 1000, &NONE)
    feed(dev, 110)
    assert(s.state() == net.FIN_WAIT_2)
    reset_ends_it(dev, s, 1001, 120)
}

#[test]
fn tcp_reset_in_close_wait() {
    let dev = device()
    var s = opened(dev)
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 100)
    sent_tcp(dev)
    assert(s.state() == net.CLOSE_WAIT)
    reset_ends_it(dev, s, 1002, 110)
}

#[test]
fn tcp_reset_in_closing() {
    let dev = device()
    var s = opened(dev)
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 110)
    sent_tcp(dev)
    assert(s.state() == net.CLOSING)
    reset_ends_it(dev, s, 1002, 120)
}

#[test]
fn tcp_reset_in_last_ack() {
    let dev = device()
    var s = opened(dev)
    tcp(PP, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 100)
    sent_tcp(dev)
    s.shutdown()
    tick(dev, 110)
    sent_tcp(dev)
    assert(s.state() == net.LAST_ACK)
    reset_ends_it(dev, s, 1002, 120)
}

#[test]
fn tcp_reset_in_time_wait() {
    let dev = device()
    var s = opened(dev)
    s.shutdown()
    tick(dev, 100)
    sent_tcp(dev)
    tcp(PP, 80, 1001, ISS +% 2, FIN | ACK, 1000, &NONE)
    feed(dev, 110)
    sent_tcp(dev)
    assert(s.state() == net.TIME_WAIT)
    reset_ends_it(dev, s, 1002, 120)
}

#[test]
fn tcp_reset_must_be_exact() {
    let dev = device()
    var s = opened(dev)
    // inside the window but not the next byte: an ACK asks the peer to
    // say it again (RFC 5961 §3.2), and the connection stays
    tcp(PP, 80, 1050, 0, RST, 0, &NONE)
    feed(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1001 && t_seq() == ISS +% 1)
    assert(s.state() == net.ESTABLISHED)
    // outside the window: dropped
    tcp(PP, 80, 5000, 0, RST, 0, &NONE)
    feed(dev, 110)
    tcp(PP, 80, 900, 0, RST, 0, &NONE)
    feed(dev, 120)
    assert(quiet(dev) && s.state() == net.ESTABLISHED)
    // a SYN on an open connection: an ACK, and the connection stays (§4.2)
    tcp_from(PEER, PP, 80, 7777, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 130)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1001)
    assert(s.state() == net.ESTABLISHED)
    s.abort()
}

#[test]
fn tcp_ack_of_what_was_never_sent() {
    let dev = device()
    var s = opened(dev)
    // ESTABLISHED: answered with an ACK and ignored (RFC 9293 §3.10.7.4)
    tcp(PP, 80, 1001, ISS +% 500, ACK, 1000, "abc")
    feed(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == ACK && t_ack() == 1001 && t_seq() == ISS +% 1)
    assert(s.readable() == 0)
    s.abort()
    tick(dev, 110)
    sent_tcp(dev)
    // SYN-RECEIVED: answered with a reset at the acknowledgment's number
    tcp_from(PEER, 40001, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 200)
    sent_tcp(dev)
    let iss = t_seq()
    tcp(40001, 80, 1001, iss +% 9, ACK, 1000, &NONE)
    feed(dev, 210)
    sent_tcp(dev)
    assert(t_flags() == RST && t_seq() == iss +% 9 && t_dport() == 40001)
}

#[test]
fn tcp_segments_for_no_connection() {
    let dev = device()
    start(dev)
    // a SYN to a port nobody listens on: RST, ACK; sequence number 0,
    // acknowledging the SYN (RFC 9293 §3.10.7.1)
    tcp_from(PEER, PP, 81, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_seq() == 0 && t_ack() == 1001)
    assert(t_sport() == 81 && t_dport() == PP && t_hlen() == 20 && t_len() == 0)
    // data without an ACK: the acknowledgment covers the data
    tcp(PP, 81, 2000, 0, 0, 1000, "abcd")
    feed(dev, 0)
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_seq() == 0 && t_ack() == 2004)
    // a segment with an ACK: RST alone, at the acknowledgment's number
    tcp(PP, 81, 2000, 0x1234_5678, ACK, 1000, &NONE)
    feed(dev, 0)
    sent_tcp(dev)
    assert(t_flags() == RST && t_seq() == 0x1234_5678)
    // a reset is never answered
    tcp(PP, 81, 2000, 0, RST, 0, &NONE)
    feed(dev, 0)
    assert(quiet(dev))
    assert(net.stats().resets == 3)
}

#[test]
fn tcp_listener_at_its_limit() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 2).unwrap()
    // two connections are the listener's limit, accepted or not
    var a = accept_one(dev, &mut l, 40000, 0)
    tcp_from(PEER, 40001, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 10)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_dport() == 40001)
    // a third SYN gets no answer: the peer will send it again
    tcp_from(PEER, 40002, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 20)
    assert(quiet(dev))
    assert(net.stats().drop_syn == 1 && net.in_use() == 2)
    // one connection ends (aborted: its reset goes out) and there is
    // room for the SYN's retransmission
    a.abort()
    tick(dev, 30)
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_seq() == ISS +% 1 && t_dport() == 40000)
    tcp_from(PEER, 40002, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 520)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_dport() == 40002)
    assert(net.in_use() == 2)
}

#[test]
fn tcp_connections_at_their_limit() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 8).unwrap()
    // [memory] net says connections = 4
    var a = accept_one(dev, &mut l, 40000, 0)
    var b = accept_one(dev, &mut l, 40001, 0)
    var c = accept_one(dev, &mut l, 40002, 0)
    var d = accept_one(dev, &mut l, 40003, 0)
    assert(net.in_use() == 4)
    tcp_from(PEER, 40004, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 10)
    assert(quiet(dev) && net.stats().drop_syn == 1)
    assert(net.try_connect(PEER, 7).err() == Some(net.Error.NoSlots))
    // d closes, and both FINs pass: it is in TIME-WAIT, nobody's
    tcp(40003, 80, 1001, ISS +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 20)
    sent_tcp(dev)
    d.close()
    tick(dev, 30)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK && t_dport() == 40003)
    tcp(40003, 80, 1002, ISS +% 2, ACK, 1000, &NONE)
    feed(dev, 40)
    assert(net.in_use() == 3)                 // LAST-ACK acknowledged: free at once
    // c closes first, so its slot waits in TIME-WAIT
    c.close()
    tick(dev, 50)
    sent_tcp(dev)
    let cseq = t_seq()
    tcp(40002, 80, 1001, cseq +% 1, FIN | ACK, 1000, &NONE)
    feed(dev, 60)
    sent_tcp(dev)
    assert(net.in_use() == 3)                 // TIME-WAIT counts
    // one slot is free, one in TIME-WAIT: two SYNs both get in, the
    // second by taking the TIME-WAIT slot
    tcp_from(PEER, 40005, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 70)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_dport() == 40005)
    tcp_from(PEER, 40006, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 80)
    sent_tcp(dev)
    assert(t_flags() == SYN | ACK && t_dport() == 40006)
    assert(net.in_use() == 4)
    a.abort()
    b.abort()
}

#[test]
fn tcp_close_resets_what_nobody_will_read() {
    let dev = device()
    var s = opened(dev)
    // closed with data received and not read: a reset, not a FIN
    // (RFC 1122 §4.2.2.13)
    tcp(PP, 80, 1001, ISS +% 1, ACK, 1000, "unread")
    feed(dev, 100)
    s.close()
    tick(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_seq() == ISS +% 1 && t_ack() == 1007)
    assert(quiet(dev) && net.in_use() == 0)
}

#[test]
fn tcp_closed_end_resets_new_data() {
    let dev = device()
    var s = opened(dev)
    s.close()
    tick(dev, 100)
    sent_tcp(dev)
    assert(t_flags() == FIN | ACK)
    assert(net.in_use() == 1)
    // the peer sends on into a connection whose handle is gone
    tcp(PP, 80, 1001, ISS +% 2, ACK, 1000, "more")
    feed(dev, 110)
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_seq() == ISS +% 2)
    assert(net.in_use() == 0)
}

#[test]
fn tcp_closed_end_waits_a_minute_in_fin_wait_2() {
    let dev = device()
    var s = opened(dev)
    s.close()
    tick(dev, 100)
    sent_tcp(dev)
    tcp(PP, 80, 1001, ISS +% 2, ACK, 1000, &NONE)
    feed(dev, 200)
    // FIN-WAIT-2 with no handle: the peer's FIN is waited for 60 s
    tick(dev, 60_199)
    assert(net.in_use() == 1)
    tick(dev, 60_200)
    assert(net.in_use() == 0 && quiet(dev))
}

#[test]
fn tcp_close_before_the_handshake_ends() {
    let dev = device()
    start(dev)
    var s = net.try_connect(PEER, 7).unwrap()
    tick(dev, 0)
    sent_tcp(dev)
    let iss = t_seq()
    let port = t_sport()
    s.close()
    tick(dev, 10)
    assert(quiet(dev) && net.in_use() == 0)
    // the peer's answer finds nothing: reset
    tcp_from(PEER, 7, port, 5000, iss +% 1, SYN | ACK, 1000, 1460, &NONE)
    feed(dev, 20)
    sent_tcp(dev)
    assert(t_flags() == RST && t_seq() == iss +% 1)
}

#[test]
fn tcp_listener_stop() {
    let dev = device()
    start(dev)
    var l = net.listen(80, 4).unwrap()
    assert(net.listen(80, 4).is_err())                    // InUse
    var a = accept_one(dev, &mut l, 40000, 0)
    // a second connection, established but not accepted
    tcp_from(PEER, 40001, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 10)
    sent_tcp(dev)
    let iss = t_seq()
    tcp(40001, 80, 1001, iss +% 1, ACK, 1000, &NONE)
    feed(dev, 20)
    l.stop()
    tick(dev, 30)
    // it is reset; the accepted one goes on
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_dport() == 40001 && t_seq() == iss +% 1)
    assert(quiet(dev) && net.in_use() == 1 && a.state() == net.ESTABLISHED)
    // and the port answers like any closed port
    tcp_from(PEER, 40002, 80, 1000, 0, SYN, 1000, 1460, &NONE)
    feed(dev, 40)
    sent_tcp(dev)
    assert(t_flags() == RST | ACK && t_ack() == 1001)
    a.abort()
}
