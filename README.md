<p align="center">
  <img src="assets/cover.jpg" alt="Shutup — 136 KB, 0% CPU microphone mute toggle for macOS, Windows, and Linux" width="100%">
</p>

# Shutup

A tiny, zero-bloat system microphone kill switch for **macOS**, **Windows**, and **Linux**.

One shortcut (`⇧⌘M` on macOS, `Ctrl+Shift+M` on Windows/Linux). One tray icon. Zero settings windows, zero analytics, zero polling, **0.0% idle CPU**.

Built after watching a 16 MB menu bar mute app burn 24+ minutes of background CPU and ship Firebase/Crashlytics just to flip a single CoreAudio bit.

---

## Download

Grab the latest prebuilt native bundle from [**Releases**](https://github.com/sukaslitno/shutup/releases/latest):

| Platform | Bundle | Shortcut | Native Stack |
|---|---|---|---|
| **macOS** (Apple Silicon & Intel, 13+) | `Shutup-macOS-universal.dmg` / `.zip` | `⇧⌘M` (layout-independent) | Swift 6 + AppKit + CoreAudio + Carbon |
| **Windows** (10 / 11, x64) | `Shutup-Windows-x64.exe` / `.zip` | `Ctrl+Shift+M` | C++17 + Win32 + WASAPI |
| **Linux** (x86_64, PipeWire & PulseAudio) | `Shutup-Linux-x86_64.tar.gz` | `Ctrl+Shift+M` (X11) / `shutup --toggle` (Wayland) | Pure C + libpulse + GDBus SNI |

> **macOS Gatekeeper note:** Builds are ad-hoc signed (no paid Apple Developer notarization yet). If macOS warns on first open, run:
> ```bash
> xattr -cr /Applications/Shutup.app
> ```

---

## What it does (and doesn't do)

- **System-wide hardware mute:** Mutes *all* controllable input devices (built-in mic, Bluetooth headsets, USB interfaces) via native HAL mute (`kAudioDevicePropertyMute` / `IAudioEndpointVolume::SetMute` / `pa_context_set_source_mute_by_index`) without touching your input gain slider.
- **Hot-plug & wake safe:** Pure event-driven OS audio listeners keep newly connected mics muted when mute is active and re-sync cleanly after sleep/wake.
- **Zero polling, 0.0% idle CPU:** No background timers, no audio input taps (never triggers the macOS orange mic dot or forces Bluetooth headphones into low-quality HFP mode), no Accessibility / Input Monitoring permissions required on macOS.
- **Minimal tray UI:**
  - **Left-click** the menu bar / tray icon → instant mute/unmute toggle.
  - **Right-click** → 3 items (`Mute / Unmute Microphone`, `Launch at Login`, `Quit`).
- **Auto-localized:** English and Russian UI strings out of the box based on OS locale.
- **Zero bloat:** No Electron, no SwiftUI, no Qt/GTK, no updater daemons, no telemetry, no sound effects.

---

## Linux Wayland shortcut

On X11, `Ctrl+Shift+M` is registered automatically. On Wayland (GNOME, KDE, Hyprland, Sway), bind your preferred shortcut to the instant UNIX-socket IPC command:

```bash
shutup --toggle    # toggles mute in <1 ms
shutup --status    # prints "muted" or "live"
```

---

## Build from source

### macOS
Requires Xcode / Swift command line tools (`macOS 13+`):
```bash
./macos/build.sh
# Output: macos/build/Shutup.app, Shutup-macOS-universal.dmg, Shutup-macOS-universal.zip
```

### Windows
Native MSVC (`cl.exe`) or cross-compile from macOS/Linux with `zig`:
```bash
./windows/build.sh
# Output: windows/build/Shutup.exe
```

### Linux
Requires `pkg-config`, `libglib2.0-dev`, and `libpulse-dev` (works with both PipeWire via `pipewire-pulse` and PulseAudio):
```bash
./linux/build.sh
# Output: linux/build/shutup
```

---

## License

[MIT](LICENSE) © [sukaslitno](https://github.com/sukaslitno)
