// Connect two virtual terminals. One stands for the FPGA UART, the
// other for Gyr Code's terminal. No physical serial devices are opened.
import Darwin
import Foundation

func terminal() -> (Int32, Int32) {
  var master: Int32 = -1
  var slave: Int32 = -1
  precondition(openpty(&master, &slave, nil, nil, nil) == 0)
  return (master, slave)
}

func receive(_ fd: Int32, _ expected: String) {
  var bytes: [UInt8] = []
  while bytes.count < expected.utf8.count {
    var p = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
    precondition(poll(&p, 1, 3000) == 1, "UART timeout")
    var chunk = [UInt8](repeating: 0, count: 512)
    let n = read(fd, &chunk, chunk.count)
    precondition(n > 0)
    bytes.append(contentsOf: chunk.prefix(n))
  }
  precondition(bytes.starts(with: expected.utf8), "UART data mismatch")
}

let (board, port) = terminal()
let (editor, console) = terminal()
let child = Process()
child.executableURL = URL(fileURLWithPath: CommandLine.arguments[1])
child.arguments = ["uart", String(cString: ttyname(port)), "115200"]
child.standardInput = FileHandle(fileDescriptor: console)
child.standardOutput = FileHandle(fileDescriptor: console)
try child.run()
receive(editor, "Connected")
try FileHandle(fileDescriptor: board).write(contentsOf: Data("led=1\r\n".utf8))
receive(editor, "led=1\r\n")
try FileHandle(fileDescriptor: editor).write(contentsOf: Data("read\r".utf8))
receive(board, "read\r")
child.terminate()
child.waitUntilExit()
precondition(child.terminationStatus == 0)
print("PASS  bidirectional UART on virtual ports")
