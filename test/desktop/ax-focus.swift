// Only send events to the widgets process launched by voiceover.sh.
import AppKit
import ApplicationServices

func fail(_ message: String) -> Never {
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(1)
}

func attribute(_ element: AXUIElement, _ name: String) -> CFTypeRef? {
    var value: CFTypeRef?
    AXUIElementCopyAttributeValue(element, name as CFString, &value)
    return value
}

let args = CommandLine.arguments
guard args.count >= 3, let pid = pid_t(args[1]),
      let app = NSRunningApplication(processIdentifier: pid), AXIsProcessTrusted()
else { fail("The widgets process and Accessibility permission are required") }

if args[2] == "activate" {
    _ = app.activate(options: [])
    usleep(300_000)
}
guard NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else {
    fail("Gyr lost the foreground")
}
if args[2] == "activate" { exit(0) }
guard args.count >= 6 else { fail("Expected role, label, value and key codes") }
for arg in args.dropFirst(5) {
    guard let key = CGKeyCode(arg) else { fail("Invalid key") }
    for down in [true, false] {
        guard let event = CGEvent(keyboardEventSource: nil, virtualKey: key, keyDown: down)
        else { fail("Could not create keyboard event") }
        event.flags = []
        event.postToPid(pid)
        usleep(45_000)
    }
}
let target = AXUIElementCreateApplication(pid)
for _ in 0..<40 {
    usleep(50_000)
    guard let item = attribute(target, "AXFocusedUIElement"),
          CFGetTypeID(item) == AXUIElementGetTypeID() else { continue }
    let control = item as! AXUIElement
    guard attribute(control, "AXRole") as? String == args[2],
          attribute(control, "AXDescription") as? String == args[3] else { continue }
    let value = attribute(control, "AXValue")
    let text = (value as? NSNumber)?.stringValue ?? (value as? String)
    if args[4] == "-" || text == args[4] { exit(0) }
}
fail("Missing expected \(args[2]) focus or value for \(args[3])")
