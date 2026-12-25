import AppKit

@MainActor
final class StatusBarController: NSObject, NSMenuDelegate {
    private let statusItem: NSStatusItem
    private let menu: NSMenu
    private let toggleItem: NSMenuItem
    private let loginItem: NSMenuItem
    private let loginItemManager: LoginItemManager
    private let onToggle: () -> Void
    private let onQuit: () -> Void

    private let mutedIcon: NSImage?
    private let activeIcon: NSImage?
    private var isMuted: Bool

    init(
        initialMuted: Bool,
        hotKeyRegistered: Bool,
        loginItemManager: LoginItemManager,
        onToggle: @escaping () -> Void,
        onQuit: @escaping () -> Void
    ) {
        self.isMuted = initialMuted
        self.loginItemManager = loginItemManager
        self.onToggle = onToggle
        self.onQuit = onQuit

        self.statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        self.statusItem.autosaveName = "com.sukaslitno.shutup.statusItem"

        let symbolConfig = NSImage.SymbolConfiguration(pointSize: 15, weight: .medium)
        self.mutedIcon = NSImage(
            systemSymbolName: "mic.slash",
            accessibilityDescription: Self.tr("mic.muted", "Microphone muted")
        )?.withSymbolConfiguration(symbolConfig)
        self.mutedIcon?.isTemplate = true

        self.activeIcon = NSImage(
            systemSymbolName: "mic.fill",
            accessibilityDescription: Self.tr("mic.live", "Microphone live")
        )?.withSymbolConfiguration(symbolConfig)
        self.activeIcon?.isTemplate = true

        self.menu = NSMenu()
        self.toggleItem = NSMenuItem(
            title: "",
            action: #selector(handleToggleMenuItem),
            keyEquivalent: "m"
        )
        self.toggleItem.keyEquivalentModifierMask = [.command, .shift]

        self.loginItem = NSMenuItem(
            title: Self.tr("menu.launchAtLogin", "Launch at Login"),
            action: #selector(handleLoginItemToggle),
            keyEquivalent: ""
        )

        super.init()

        self.menu.delegate = self
        self.toggleItem.target = self
        self.loginItem.target = self

        let quitItem = NSMenuItem(
            title: Self.tr("menu.quit", "Quit"),
            action: #selector(handleQuitMenuItem),
            keyEquivalent: "q"
        )
        quitItem.target = self

        menu.addItem(toggleItem)
        if !hotKeyRegistered {
            let warningItem = NSMenuItem(
                title: Self.tr("menu.hotkeyBusy", "Shortcut ⇧⌘M is used by another app"),
                action: nil,
                keyEquivalent: ""
            )
            warningItem.isEnabled = false
            menu.addItem(warningItem)
        }
        menu.addItem(.separator())
        menu.addItem(loginItem)
        menu.addItem(.separator())
        menu.addItem(quitItem)

        if let button = statusItem.button {
            button.target = self
            button.action = #selector(handleStatusButtonClick(_:))
            button.sendAction(on: [.leftMouseUp, .rightMouseUp])
            button.imagePosition = .imageOnly
        }

        applyVisualState()
        refreshMenuState()
    }

    func update(isMuted: Bool) {
        self.isMuted = isMuted
        applyVisualState()
        refreshMenuState()
    }

    private func applyVisualState() {
        guard let button = statusItem.button else { return }
        button.image = isMuted ? mutedIcon : activeIcon
        button.toolTip = isMuted
            ? Self.tr("tooltip.muted", "Shutup — Microphone muted (⇧⌘M)")
            : Self.tr("tooltip.live", "Shutup — Microphone live (⇧⌘M)")
    }

    private func refreshMenuState() {
        toggleItem.title = isMuted
            ? Self.tr("menu.unmute", "Unmute Microphone")
            : Self.tr("menu.mute", "Mute Microphone")
        loginItem.state = loginItemManager.isEnabled ? .on : .off
    }

    @objc private func handleStatusButtonClick(_ sender: NSStatusBarButton) {
        guard let event = NSApp.currentEvent else {
            onToggle()
            return
        }

        let openMenu = event.type == .rightMouseUp
            || (event.type == .leftMouseUp && event.modifierFlags.contains(.control))

        if openMenu {
            refreshMenuState()
            statusItem.menu = menu
            statusItem.button?.performClick(nil)
        } else {
            onToggle()
        }
    }

    func menuDidClose(_ menu: NSMenu) {
        statusItem.menu = nil
    }

    @objc private func handleToggleMenuItem() {
        onToggle()
    }

    @objc private func handleLoginItemToggle() {
        let desired = !loginItemManager.isEnabled
        _ = loginItemManager.setEnabled(desired)
        refreshMenuState()
    }

    @objc private func handleQuitMenuItem() {
        onQuit()
    }

    private static func tr(_ key: String, _ fallback: String) -> String {
        NSLocalizedString(key, tableName: nil, bundle: .main, value: fallback, comment: "")
    }
}
