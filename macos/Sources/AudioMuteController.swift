import CoreAudio
import Foundation

final class AudioMuteController: @unchecked Sendable {
    private enum ControlMethod {
        case mute(elements: [UInt32])
        case volume(elements: [UInt32])
    }

    private struct InputDevice {
        let id: AudioDeviceID
        let uid: String
        let method: ControlMethod
    }

    private struct ListenerRegistration {
        var address: AudioObjectPropertyAddress
        let block: AudioObjectPropertyListenerBlock
    }

    private static let savedVolumesDefaultsKey = "savedInputVolumes"
    private static let selfApplyGraceSeconds: TimeInterval = 0.35

    private let queue = DispatchQueue(label: "com.sukaslitno.shutup.coreaudio", qos: .userInteractive)
    private let defaults = UserDefaults.standard

    private var onStateChange: (@Sendable (Bool) -> Void)?
    private var isMuted: Bool = false
    private var lastSelfApplyUptime: TimeInterval = 0
    private var savedVolumes: [String: Float32] = [:]

    private var systemListeners: [ListenerRegistration] = []
    private var deviceListeners: [AudioDeviceID: [ListenerRegistration]] = [:]
    private var knownDeviceIDs: Set<AudioDeviceID> = []
    private var isStarted: Bool = false

    init() {
        if let stored = defaults.dictionary(forKey: Self.savedVolumesDefaultsKey) as? [String: Double] {
            for (uid, value) in stored where value > 0.001 && value <= 1.0 {
                savedVolumes[uid] = Float32(value)
            }
        }
    }

    deinit {
        stop()
    }

    @discardableResult
    func start(onStateChange: @escaping @Sendable (Bool) -> Void) -> Bool {
        return queue.sync {
            self.onStateChange = onStateChange
            let devices = Self.controllableInputDevices()
            self.knownDeviceIDs = Set(devices.map(\.id))
            self.isMuted = Self.readSystemMutedState(devices: devices)

            if self.isMuted {
                self.applyMuteLocked(true, to: devices)
            }

            if !self.isStarted {
                self.installSystemListenersLocked()
                self.syncDeviceListenersLocked(devices: devices)
                self.isStarted = true
            }
            return self.isMuted
        }
    }

    func stop() {
        queue.sync {
            guard self.isStarted else { return }
            self.removeAllDeviceListenersLocked()
            self.removeSystemListenersLocked()
            self.knownDeviceIDs.removeAll()
            self.onStateChange = nil
            self.isStarted = false
        }
    }

    @discardableResult
    func toggleMute() -> Bool {
        return queue.sync {
            let target = !self.isMuted
            self.setMutedLocked(target)
            return self.isMuted
        }
    }

    @discardableResult
    func setMuted(_ muted: Bool) -> Bool {
        return queue.sync {
            self.setMutedLocked(muted)
            return self.isMuted
        }
    }

    func currentMutedState() -> Bool {
        return queue.sync {
            self.isMuted
        }
    }

    func handleSystemWake() {
        queue.asyncAfter(deadline: .now() + 0.4) { [weak self] in
            guard let self, self.isStarted else { return }
            let devices = Self.controllableInputDevices()
            self.syncDeviceListenersLocked(devices: devices)
            self.knownDeviceIDs = Set(devices.map(\.id))

            if self.isMuted {
                self.applyMuteLocked(true, to: devices)
            } else {
                let actual = Self.readSystemMutedState(devices: devices)
                self.updateStateAndNotifyLocked(actual)
            }
        }
    }

    // MARK: - CoreAudio State Mutations (queue-isolated)

    private func setMutedLocked(_ muted: Bool) {
        let devices = Self.controllableInputDevices()
        self.syncDeviceListenersLocked(devices: devices)
        self.knownDeviceIDs = Set(devices.map(\.id))
        self.isMuted = muted
        self.applyMuteLocked(muted, to: devices)
    }

    private func applyMuteLocked(_ muted: Bool, to devices: [InputDevice]) {
        guard !devices.isEmpty else { return }
        self.lastSelfApplyUptime = ProcessInfo.processInfo.systemUptime
        var didUpdateSavedVolumes = false

        for device in devices {
            switch device.method {
            case .mute(let elements):
                var value: UInt32 = muted ? 1 : 0
                let size = UInt32(MemoryLayout<UInt32>.size)
                for element in elements {
                    var addr = AudioObjectPropertyAddress(
                        mSelector: kAudioDevicePropertyMute,
                        mScope: kAudioObjectPropertyScopeInput,
                        mElement: element
                    )
                    AudioObjectSetPropertyData(device.id, &addr, 0, nil, size, &value)
                }

            case .volume(let elements):
                let size = UInt32(MemoryLayout<Float32>.size)
                if muted {
                    let current = Self.readMaxVolume(deviceID: device.id, elements: elements)
                    if current > 0.001 {
                        savedVolumes[device.uid] = current
                        didUpdateSavedVolumes = true
                    }
                    var zero: Float32 = 0.0
                    for element in elements {
                        var addr = AudioObjectPropertyAddress(
                            mSelector: kAudioDevicePropertyVolumeScalar,
                            mScope: kAudioObjectPropertyScopeInput,
                            mElement: element
                        )
                        AudioObjectSetPropertyData(device.id, &addr, 0, nil, size, &zero)
                    }
                } else {
                    let saved = savedVolumes[device.uid] ?? 0.5
                    var restore: Float32 = min(max(saved, 0.05), 1.0)
                    for element in elements {
                        var addr = AudioObjectPropertyAddress(
                            mSelector: kAudioDevicePropertyVolumeScalar,
                            mScope: kAudioObjectPropertyScopeInput,
                            mElement: element
                        )
                        AudioObjectSetPropertyData(device.id, &addr, 0, nil, size, &restore)
                    }
                }
            }
        }

        if didUpdateSavedVolumes {
            var dict: [String: Double] = [:]
            for (uid, vol) in savedVolumes {
                dict[uid] = Double(vol)
            }
            defaults.set(dict, forKey: Self.savedVolumesDefaultsKey)
        }
    }

    private func updateStateAndNotifyLocked(_ newState: Bool) {
        guard newState != self.isMuted else { return }
        self.isMuted = newState
        self.onStateChange?(newState)
    }

    // MARK: - Event-Driven Listeners (zero polling)

    private func installSystemListenersLocked() {
        let systemObject = AudioObjectID(kAudioObjectSystemObject)

        let devicesAddr = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        addSystemListenerLocked(object: systemObject, address: devicesAddr) { [weak self] _, _ in
            self?.handleDeviceListChangedLocked()
        }

        let defaultInputAddr = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultInputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        addSystemListenerLocked(object: systemObject, address: defaultInputAddr) { [weak self] _, _ in
            self?.handleDefaultInputChangedLocked()
        }
    }

    private func addSystemListenerLocked(
        object: AudioObjectID,
        address: AudioObjectPropertyAddress,
        block: @escaping AudioObjectPropertyListenerBlock
    ) {
        var addr = address
        let status = AudioObjectAddPropertyListenerBlock(object, &addr, queue, block)
        if status == noErr {
            systemListeners.append(ListenerRegistration(address: addr, block: block))
        }
    }

    private func removeSystemListenersLocked() {
        let systemObject = AudioObjectID(kAudioObjectSystemObject)
        for reg in systemListeners {
            var addr = reg.address
            AudioObjectRemovePropertyListenerBlock(systemObject, &addr, queue, reg.block)
        }
        systemListeners.removeAll()
    }

    private func syncDeviceListenersLocked(devices: [InputDevice]) {
        let activeIDs = Set(devices.map(\.id))

        for oldID in Array(deviceListeners.keys) where !activeIDs.contains(oldID) {
            removeListenersLocked(for: oldID)
        }

        for device in devices where deviceListeners[device.id] == nil {
            var regs: [ListenerRegistration] = []
            let selector: AudioObjectPropertySelector
            switch device.method {
            case .mute:
                selector = kAudioDevicePropertyMute
            case .volume:
                selector = kAudioDevicePropertyVolumeScalar
            }

            var addr = AudioObjectPropertyAddress(
                mSelector: selector,
                mScope: kAudioObjectPropertyScopeInput,
                mElement: kAudioObjectPropertyElementWildcard
            )
            let devID = device.id
            let block: AudioObjectPropertyListenerBlock = { [weak self] _, _ in
                self?.handleDevicePropertyChangedLocked(deviceID: devID)
            }
            if AudioObjectAddPropertyListenerBlock(devID, &addr, queue, block) == noErr {
                regs.append(ListenerRegistration(address: addr, block: block))
            }
            deviceListeners[devID] = regs
        }
    }

    private func removeListenersLocked(for deviceID: AudioDeviceID) {
        guard let regs = deviceListeners.removeValue(forKey: deviceID) else { return }
        for reg in regs {
            var addr = reg.address
            AudioObjectRemovePropertyListenerBlock(deviceID, &addr, queue, reg.block)
        }
    }

    private func removeAllDeviceListenersLocked() {
        for devID in Array(deviceListeners.keys) {
            removeListenersLocked(for: devID)
        }
    }

    private func handleDeviceListChangedLocked() {
        let devices = Self.controllableInputDevices()
        let currentIDs = Set(devices.map(\.id))
        let addedIDs = currentIDs.subtracting(knownDeviceIDs)

        syncDeviceListenersLocked(devices: devices)
        knownDeviceIDs = currentIDs

        if isMuted && !addedIDs.isEmpty {
            let addedDevices = devices.filter { addedIDs.contains($0.id) }
            applyMuteLocked(true, to: addedDevices)
            return
        }

        if !devices.isEmpty && !isMuted {
            let actual = Self.readSystemMutedState(devices: devices)
            updateStateAndNotifyLocked(actual)
        }
    }

    private func handleDefaultInputChangedLocked() {
        let devices = Self.controllableInputDevices()
        syncDeviceListenersLocked(devices: devices)
        knownDeviceIDs = Set(devices.map(\.id))

        if isMuted {
            applyMuteLocked(true, to: devices)
            return
        }

        let actual = Self.readSystemMutedState(devices: devices)
        updateStateAndNotifyLocked(actual)
    }

    private func handleDevicePropertyChangedLocked(deviceID: AudioDeviceID) {
        let elapsed = ProcessInfo.processInfo.systemUptime - lastSelfApplyUptime
        if elapsed < Self.selfApplyGraceSeconds {
            return
        }

        let devices = Self.controllableInputDevices()
        guard !devices.isEmpty else { return }

        if let defaultID = Self.defaultInputDeviceID(),
           let defaultDev = devices.first(where: { $0.id == defaultID }) {
            guard deviceID == defaultID else { return }
            let actual = Self.isDeviceMuted(defaultDev)
            updateStateAndNotifyLocked(actual)
        } else {
            let actual = Self.readSystemMutedState(devices: devices)
            updateStateAndNotifyLocked(actual)
        }
    }

    // MARK: - CoreAudio Query Helpers

    private static func defaultInputDeviceID() -> AudioDeviceID? {
        var addr = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultInputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var deviceID = AudioDeviceID(0)
        var size = UInt32(MemoryLayout<AudioDeviceID>.size)
        let status = AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject),
            &addr,
            0,
            nil,
            &size,
            &deviceID
        )
        guard status == noErr, deviceID != kAudioObjectUnknown else { return nil }
        return deviceID
    }

    private static func controllableInputDevices() -> [InputDevice] {
        var addr = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var propSize: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(
            AudioObjectID(kAudioObjectSystemObject),
            &addr,
            0,
            nil,
            &propSize
        ) == noErr, propSize > 0 else {
            return []
        }

        let count = Int(propSize) / MemoryLayout<AudioDeviceID>.size
        var deviceIDs = [AudioDeviceID](repeating: 0, count: count)
        guard AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject),
            &addr,
            0,
            nil,
            &propSize,
            &deviceIDs
        ) == noErr else {
            return []
        }

        var result: [InputDevice] = []
        result.reserveCapacity(deviceIDs.count)

        for devID in deviceIDs {
            guard isDeviceAlive(devID) else { continue }
            let channels = inputChannelCount(devID)
            guard channels > 0 else { continue }

            guard let method = detectControlMethod(deviceID: devID, inputChannels: channels) else {
                continue
            }
            let uid = deviceUID(devID) ?? "dev-\(devID)"
            result.append(InputDevice(id: devID, uid: uid, method: method))
        }
        return result
    }

    private static func isDeviceAlive(_ deviceID: AudioDeviceID) -> Bool {
        var addr = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyDeviceIsAlive,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        guard AudioObjectHasProperty(deviceID, &addr) else { return true }
        var alive: UInt32 = 0
        var size = UInt32(MemoryLayout<UInt32>.size)
        guard AudioObjectGetPropertyData(deviceID, &addr, 0, nil, &size, &alive) == noErr else {
            return false
        }
        return alive != 0
    }

    private static func inputChannelCount(_ deviceID: AudioDeviceID) -> Int {
        var addr = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamConfiguration,
            mScope: kAudioObjectPropertyScopeInput,
            mElement: kAudioObjectPropertyElementMain
        )
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(deviceID, &addr, 0, nil, &size) == noErr,
              size > 0 else {
            return 0
        }

        let raw = UnsafeMutableRawPointer.allocate(
            byteCount: Int(size),
            alignment: MemoryLayout<AudioBufferList>.alignment
        )
        defer { raw.deallocate() }

        guard AudioObjectGetPropertyData(deviceID, &addr, 0, nil, &size, raw) == noErr else {
            return 0
        }

        let bufferList = UnsafeMutableAudioBufferListPointer(
            raw.assumingMemoryBound(to: AudioBufferList.self)
        )
        return bufferList.reduce(0) { $0 + Int($1.mNumberChannels) }
    }

    private static func detectControlMethod(
        deviceID: AudioDeviceID,
        inputChannels: Int
    ) -> ControlMethod? {
        if isSettable(deviceID: deviceID, selector: kAudioDevicePropertyMute, element: kAudioObjectPropertyElementMain) {
            return .mute(elements: [kAudioObjectPropertyElementMain])
        }

        let muteChannels = (1...inputChannels).map(UInt32.init).filter {
            isSettable(deviceID: deviceID, selector: kAudioDevicePropertyMute, element: $0)
        }
        if !muteChannels.isEmpty {
            return .mute(elements: muteChannels)
        }

        if isSettable(deviceID: deviceID, selector: kAudioDevicePropertyVolumeScalar, element: kAudioObjectPropertyElementMain) {
            return .volume(elements: [kAudioObjectPropertyElementMain])
        }

        let volChannels = (1...inputChannels).map(UInt32.init).filter {
            isSettable(deviceID: deviceID, selector: kAudioDevicePropertyVolumeScalar, element: $0)
        }
        if !volChannels.isEmpty {
            return .volume(elements: volChannels)
        }

        return nil
    }

    private static func isSettable(
        deviceID: AudioDeviceID,
        selector: AudioObjectPropertySelector,
        element: AudioObjectPropertyElement
    ) -> Bool {
        var addr = AudioObjectPropertyAddress(
            mSelector: selector,
            mScope: kAudioObjectPropertyScopeInput,
            mElement: element
        )
        guard AudioObjectHasProperty(deviceID, &addr) else { return false }
        var settable: DarwinBoolean = false
        guard AudioObjectIsPropertySettable(deviceID, &addr, &settable) == noErr else {
            return false
        }
        return settable.boolValue
    }

    private static func deviceUID(_ deviceID: AudioDeviceID) -> String? {
        var addr = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyDeviceUID,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var cfUID: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(deviceID, &addr, 0, nil, &size, &cfUID) == noErr,
              let uid = cfUID?.takeRetainedValue() else {
            return nil
        }
        return uid as String
    }

    private static func readSystemMutedState(devices: [InputDevice]) -> Bool {
        guard !devices.isEmpty else { return false }
        if let defaultID = defaultInputDeviceID(),
           let defaultDev = devices.first(where: { $0.id == defaultID }) {
            return isDeviceMuted(defaultDev)
        }
        return devices.allSatisfy(isDeviceMuted)
    }

    private static func isDeviceMuted(_ device: InputDevice) -> Bool {
        switch device.method {
        case .mute(let elements):
            return elements.allSatisfy { element in
                var addr = AudioObjectPropertyAddress(
                    mSelector: kAudioDevicePropertyMute,
                    mScope: kAudioObjectPropertyScopeInput,
                    mElement: element
                )
                var val: UInt32 = 0
                var size = UInt32(MemoryLayout<UInt32>.size)
                guard AudioObjectGetPropertyData(device.id, &addr, 0, nil, &size, &val) == noErr else {
                    return false
                }
                return val != 0
            }

        case .volume(let elements):
            return readMaxVolume(deviceID: device.id, elements: elements) <= 0.001
        }
    }

    private static func readMaxVolume(deviceID: AudioDeviceID, elements: [UInt32]) -> Float32 {
        var maxVal: Float32 = 0
        for element in elements {
            var addr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyVolumeScalar,
                mScope: kAudioObjectPropertyScopeInput,
                mElement: element
            )
            var val: Float32 = 0
            var size = UInt32(MemoryLayout<Float32>.size)
            if AudioObjectGetPropertyData(deviceID, &addr, 0, nil, &size, &val) == noErr {
                maxVal = max(maxVal, val)
            }
        }
        return maxVal
    }
}
