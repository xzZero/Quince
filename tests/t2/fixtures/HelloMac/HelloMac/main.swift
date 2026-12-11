import AppKit

if CommandLine.arguments.contains("--print") {
    print("hello from macOS")
    exit(0)
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)
let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 400, height: 300),
                      styleMask: [.titled, .closable], backing: .buffered, defer: false)
window.title = "HelloMac"
window.makeKeyAndOrderFront(nil)
app.run()
