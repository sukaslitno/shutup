import AppKit

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    private let audioController = AudioMuteController()
    private let hotKeyManager = HotKeyManager()
    private let loginItemManager = LoginItemManager()
    private var statusBarController: StatusBarController?
    private var wakeObserver: NSObjectProtocol?

    func applicationDidFinishLaunching(_ notification: Notification) {
        let defaults = UserDefaults.standard
        if !defaults.bool(forKey: "didInitialLoginItemSetup"),
           Bundle.main.bundlePath.hasPrefix("/Applications/") {
            if loginItemManager.setEnabled(true) {
                defaults.set(true, forKey: "didInitialLoginItemSetup")
            }
        }

        let initialMuted = audioController.start { [weak self] isMuted in
            Task { @MainActor in
                self?.statusBarController?.update(isMuted: isMuted)
            }
        }

        let hotKeyRegistered = hotKeyManager.registerDefaultToggle { [weak self] in
            Task { @MainActor in
                self?.toggleMute()
            }
        }

        let controller = StatusBarController(
            initialMuted: initialMuted,
            hotKeyRegistered: hotKeyRegistered,
            loginItemManager: loginItemManager,
            onToggle: { [weak self] in
                self?.toggleMute()
            },
            onQuit: {
                NSApplication.shared.terminate(nil)
            }
        )
        statusBarController = controller

        wakeObserver = NSWorkspace.shared.notificationCenter.addObserver(
            forName: NSWorkspace.didWakeNotification,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            Task { @MainActor in
                self?.audioController.handleSystemWake()
            }
        }
    }

    func applicationWillTerminate(_ notification: Notification) {
        if let observer = wakeObserver {
            NSWorkspace.shared.notificationCenter.removeObserver(observer)
            wakeObserver = nil
        }
        hotKeyManager.unregister()
        audioController.stop()
    }

    private func toggleMute() {
        let newState = audioController.toggleMute()
        statusBarController?.update(isMuted: newState)
    }
}
