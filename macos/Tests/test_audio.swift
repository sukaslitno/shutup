import CoreAudio
import Foundation

struct DeviceSnapshot {
    let id: AudioDeviceID
    let name: String
    let mute: UInt32
    let volume: Float32?
}

final class StateRecorder: @unchecked Sendable {
    private let lock = NSLock()
    private var values: [Bool] = []
    let semaphore = DispatchSemaphore(value: 0)

    func record(_ value: Bool) {
        lock.lock()
        values.append(value)
        lock.unlock()
        semaphore.signal()
    }

    func snapshot() -> [Bool] {
        lock.lock()
        defer { lock.unlock() }
        return values
    }
}

@main
enum AudioTests {
    static func snapshotDevices() -> [DeviceSnapshot] {
        var addr = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var propSize: UInt32 = 0
        AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &propSize)
        var ids = [AudioDeviceID](repeating: 0, count: Int(propSize) / MemoryLayout<AudioDeviceID>.size)
        AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &propSize, &ids)

        var result: [DeviceSnapshot] = []
        for id in ids {
            var muteAddr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyMute,
                mScope: kAudioObjectPropertyScopeInput,
                mElement: kAudioObjectPropertyElementMain
            )
            guard AudioObjectHasProperty(id, &muteAddr) else { continue }
            var settable: DarwinBoolean = false
            AudioObjectIsPropertySettable(id, &muteAddr, &settable)
            guard settable.boolValue else { continue }

            var muteVal: UInt32 = 0
            var s = UInt32(MemoryLayout<UInt32>.size)
            guard AudioObjectGetPropertyData(id, &muteAddr, 0, nil, &s, &muteVal) == noErr else { continue }

            var volAddr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyVolumeScalar,
                mScope: kAudioObjectPropertyScopeInput,
                mElement: kAudioObjectPropertyElementMain
            )
            var vol: Float32? = nil
            if AudioObjectHasProperty(id, &volAddr) {
                var v: Float32 = 0
                var vs = UInt32(MemoryLayout<Float32>.size)
                if AudioObjectGetPropertyData(id, &volAddr, 0, nil, &vs, &v) == noErr {
                    vol = v
                }
            }

            var nameAddr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyDeviceNameCFString,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            var cfName: Unmanaged<CFString>?
            var ns = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
            AudioObjectGetPropertyData(id, &nameAddr, 0, nil, &ns, &cfName)
            let name = (cfName?.takeRetainedValue() as String?) ?? "dev-\(id)"

            result.append(DeviceSnapshot(id: id, name: name, mute: muteVal, volume: vol))
        }
        return result
    }

    static func fail(_ msg: String) -> Never {
        fputs("FAIL: \(msg)\n", stderr)
        exit(1)
    }

    static func main() {
        let before = snapshotDevices()
        guard !before.isEmpty else {
            fail("No controllable input devices found for test")
        }
        print("Initial devices: \(before.map { "\($0.name)[mute=\($0.mute), vol=\($0.volume.map { String(format: "%.3f", $0) } ?? "nil")]" }.joined(separator: ", "))")

        let recorder = StateRecorder()
        let controller = AudioMuteController()
        let initialMuted = controller.start { newState in
            recorder.record(newState)
        }

        // 1. Toggle once and check every controllable device flipped while preserving volume.
        let toggled = controller.toggleMute()
        guard toggled == !initialMuted else { fail("toggleMute did not invert state") }
        let afterFirst = snapshotDevices()
        for (orig, cur) in zip(before, afterFirst) {
            let expectedMute: UInt32 = toggled ? 1 : 0
            guard cur.mute == expectedMute else {
                fail("Device \(cur.name) expected mute=\(expectedMute), got \(cur.mute)")
            }
            if let ov = orig.volume, let cv = cur.volume {
                guard abs(ov - cv) < 0.01 else {
                    fail("Device \(cur.name) volume changed unexpectedly: \(ov) -> \(cv)")
                }
            }
        }
        print("PASS: toggle #1 -> muted=\(toggled), all devices updated & volumes preserved")

        // 2. Toggle back and verify exact restoration.
        let restored = controller.toggleMute()
        guard restored == initialMuted else { fail("second toggleMute did not restore state") }
        let afterSecond = snapshotDevices()
        for (orig, cur) in zip(before, afterSecond) {
            guard cur.mute == orig.mute else {
                fail("Device \(cur.name) did not restore mute=\(orig.mute), got \(cur.mute)")
            }
        }
        print("PASS: toggle #2 -> restored muted=\(restored)")

        // 3. Test external CoreAudio listener delivery (after grace window).
        Thread.sleep(forTimeInterval: 0.45)

        var defAddr = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultInputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var defID: AudioDeviceID = 0
        var defSize = UInt32(MemoryLayout<AudioDeviceID>.size)
        AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &defAddr, 0, nil, &defSize, &defID)

        if let target = before.first(where: { $0.id == defID }) {
            var muteAddr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyMute,
                mScope: kAudioObjectPropertyScopeInput,
                mElement: kAudioObjectPropertyElementMain
            )
            var flipped: UInt32 = initialMuted ? 0 : 1
            let size = UInt32(MemoryLayout<UInt32>.size)
            AudioObjectSetPropertyData(target.id, &muteAddr, 0, nil, size, &flipped)

            let waitResult = recorder.semaphore.wait(timeout: .now() + 2.0)
            var restoreVal: UInt32 = target.mute
            AudioObjectSetPropertyData(target.id, &muteAddr, 0, nil, size, &restoreVal)

            guard waitResult == .success else {
                fail("Did not receive external CoreAudio property listener callback within 2s")
            }
            let states = recorder.snapshot()
            guard states.contains(!initialMuted) else {
                fail("Expected external callback with \(!initialMuted), got \(states)")
            }
            print("PASS: external CoreAudio mutation triggered zero-polling listener -> \(states)")
        }

        controller.stop()
        let finalSnap = snapshotDevices()
        for orig in before {
            if let cur = finalSnap.first(where: { $0.id == orig.id }), cur.mute != orig.mute {
                var muteAddr = AudioObjectPropertyAddress(
                    mSelector: kAudioDevicePropertyMute,
                    mScope: kAudioObjectPropertyScopeInput,
                    mElement: kAudioObjectPropertyElementMain
                )
                var v = orig.mute
                AudioObjectSetPropertyData(orig.id, &muteAddr, 0, nil, UInt32(MemoryLayout<UInt32>.size), &v)
            }
        }
        print("ALL COREAUDIO TESTS PASSED")
    }
}
