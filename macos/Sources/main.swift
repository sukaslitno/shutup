import AppKit

MainActor.assumeIsolated {
    // Single-instance guard: exit immediately if Shutup is already running.
    if let bundleID = Bundle.main.bundleIdentifier {
        let running = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID)
        if running.count > 1 {
            exit(0)
        }
    }

    let app = NSApplication.shared
    app.setActivationPolicy(.accessory)

    let delegate = AppDelegate()
    app.delegate = delegate
    app.run()
}
