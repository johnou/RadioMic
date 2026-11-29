import CoreAudio
import Foundation

struct RouteError: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

// All property queries run on the engine's control queue, outside the IOProc.
enum HAL {
    static let system = AudioObjectID(kAudioObjectSystemObject)
    static let global = kAudioObjectPropertyScopeGlobal
    static let input = kAudioObjectPropertyScopeInput
    static let output = kAudioObjectPropertyScopeOutput

    static func address(_ selector: AudioObjectPropertySelector,
                        _ scope: AudioObjectPropertyScope = global) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
    }

    static func check(_ status: OSStatus, _ operation: String) throws {
        guard status == noErr else {
            throw RouteError("\(operation) failed (Core Audio \(status)). Check both devices in Audio MIDI Setup and press Retry.")
        }
    }

    static func value<T>(_ id: AudioObjectID, _ selector: AudioObjectPropertySelector,
                         initial: T) throws -> T {
        var property = address(selector)
        var value = initial
        var size = UInt32(MemoryLayout<T>.size)
        try withUnsafeMutableBytes(of: &value) { bytes in
            try check(AudioObjectGetPropertyData(id, &property, 0, nil, &size, bytes.baseAddress!), "Reading audio device property")
        }
        guard size == MemoryLayout<T>.size else { throw RouteError("Incomplete Core Audio property. Press Retry.") }
        return value
    }

    static func array<T>(_ id: AudioObjectID, _ selector: AudioObjectPropertySelector,
                         _ scope: AudioObjectPropertyScope = global, initial: T) throws -> [T] {
        var property = address(selector, scope)
        var size: UInt32 = 0
        try check(AudioObjectGetPropertyDataSize(id, &property, 0, nil, &size), "Reading audio device list size")
        let stride = MemoryLayout<T>.stride
        guard size > 0 else { return [] }
        guard Int(size) % stride == 0 else { throw RouteError("Invalid Core Audio array size. Press Retry.") }
        var values = Array(repeating: initial, count: Int(size) / stride)
        try values.withUnsafeMutableBytes { bytes in
            try check(AudioObjectGetPropertyData(id, &property, 0, nil, &size, bytes.baseAddress!), "Reading audio device list")
        }
        return Array(values.prefix(Int(size) / stride))
    }

    static func object<T>(_ id: AudioObjectID, _ selector: AudioObjectPropertySelector,
                          as type: T.Type) throws -> T {
        var property = address(selector)
        var ref: Unmanaged<CFTypeRef>?
        var size = UInt32(MemoryLayout.size(ofValue: ref))
        try check(AudioObjectGetPropertyData(id, &property, 0, nil, &size, &ref), "Reading audio device metadata")
        guard let object = ref?.takeRetainedValue() as? T else {
            throw RouteError("Audio device returned invalid metadata. Check Audio MIDI Setup and press Retry.")
        }
        return object
    }

    static func device(for uid: String) throws -> AudioDeviceID {
        var property = address(kAudioHardwarePropertyTranslateUIDToDevice)
        let string = uid as CFString
        var qualifier = Unmanaged.passUnretained(string)
        var device = AudioDeviceID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout.size(ofValue: device))
        try withExtendedLifetime(string) {
            try check(AudioObjectGetPropertyData(system, &property, UInt32(MemoryLayout.size(ofValue: qualifier)),
                                                 &qualifier, &size, &device), "Resolving device UID")
        }
        return device
    }

    // StreamConfiguration is the AudioBufferList shape passed to the device IOProc.
    static func bufferWidths(_ id: AudioObjectID, _ scope: AudioObjectPropertyScope) throws -> [Int] {
        var property = address(kAudioDevicePropertyStreamConfiguration, scope)
        var size: UInt32 = 0
        try check(AudioObjectGetPropertyDataSize(id, &property, 0, nil, &size), "Reading channel layout size")
        guard size > 0 else { return [] }
        let bufferOffset = MemoryLayout<AudioBufferList>.offset(of: \.mBuffers)!
        let storage = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { storage.deallocate() }
        try check(AudioObjectGetPropertyData(id, &property, 0, nil, &size, storage), "Reading channel layout")
        guard Int(size) >= bufferOffset else { throw RouteError("Incomplete audio buffer list. Press Retry.") }
        let list = storage.assumingMemoryBound(to: AudioBufferList.self)
        let count = Int(list.pointee.mNumberBuffers)
        guard count <= (Int(size) - bufferOffset) / MemoryLayout<AudioBuffer>.stride else {
            throw RouteError("Invalid audio buffer count. Press Retry.")
        }
        return UnsafeMutableAudioBufferListPointer(list).map { Int($0.mNumberChannels) }
    }

    static func supports48kHz(_ device: AudioDeviceID) -> Bool {
        let ranges = try? array(device, kAudioDevicePropertyAvailableNominalSampleRates, initial: AudioValueRange())
        return ranges?.contains { $0.mMinimum <= 48_000 && $0.mMaximum >= 48_000 } ?? false
    }
}
