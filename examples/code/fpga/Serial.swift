import Darwin
import Foundation

// The terminal owns the PTY. Connect it to one callout device in raw
// 8N1 mode, keeping control bytes intact in both directions.
func serial(_ device: String, _ rate: String) throws {
  guard device.range(of: #"^/dev/(cu\.[^/]+|ttys[0-9]+)$"#, options: .regularExpression) != nil,
    let baud = speed_t(rate), baud > 0
  else { throw Failure("Invalid serial port or baud rate") }
  let fd = open(device, O_RDWR | O_NOCTTY | O_NONBLOCK)
  guard fd >= 0 else { throw Failure("\(device): \(String(cString:strerror(errno)))") }
  defer { close(fd) }
  var original = termios()
  var input = termios()
  guard tcgetattr(fd, &original) == 0, tcgetattr(STDIN_FILENO, &input) == 0 else {
    throw Failure("UART requires a serial device and a terminal")
  }
  signal(SIGHUP) { _ in cancelled = true }
  var port = original
  var tty = input
  cfmakeraw(&port)
  cfmakeraw(&tty)
  port.c_cflag = tcflag_t(CS8 | CLOCAL | CREAD)
  guard cfsetspeed(&port, baud) == 0, tcsetattr(fd, TCSANOW, &port) == 0 else {
    throw Failure("Cannot set \(rate) baud on \(device)")
  }
  defer { tcsetattr(fd, TCSANOW, &original) }
  guard tcsetattr(STDIN_FILENO, TCSANOW, &tty) == 0 else {
    throw Failure("Cannot set up the terminal")
  }
  defer { tcsetattr(STDIN_FILENO, TCSANOW, &input) }
  print("Connected to \(device) at \(baud) baud. Restart the terminal to disconnect.\r")
  fflush(stdout)
  var peers = [
    pollfd(fd: fd, events: Int16(POLLIN), revents: 0),
    pollfd(fd: STDIN_FILENO, events: Int16(POLLIN), revents: 0),
  ]
  var bytes = [UInt8](repeating: 0, count: 4096)
  while !cancelled {
    if poll(&peers, 2, 100) < 0 {
      if errno == EINTR { continue }
      throw Failure("Serial polling failed")
    }
    for peer in peers where peer.revents != 0 {
      if peer.revents & Int16(POLLIN) == 0 { return }
      let n = read(peer.fd, &bytes, bytes.count)
      if n < 0 && (errno == EAGAIN || errno == EINTR) { continue }
      if n <= 0 { return }
      let dest = peer.fd == fd ? STDOUT_FILENO : fd
      try bytes.withUnsafeBytes { data in
        var sent = 0
        while sent < n && !cancelled {
          var out = pollfd(fd: dest, events: Int16(POLLOUT), revents: 0)
          if poll(&out, 1, 100) == 0 { continue }
          let count = write(dest, data.baseAddress!.advanced(by: sent), n - sent)
          if count < 0 && (errno == EAGAIN || errno == EINTR) { continue }
          guard count > 0 else { throw Failure("Serial device disconnected") }
          sent += count
        }
      }
    }
  }
}
