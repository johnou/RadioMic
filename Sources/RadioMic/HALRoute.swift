import CoreAudio
import Foundation

struct HALChannel: Equatable {
    let bufferIndex: Int
    let channelIndex: Int
    let channelsInBuffer: Int
}

final class HALRoute {
    static let feederUID = "local.radiomic.feeder"
    static let publicUID = "local.radiomic.microphone"
    private static let unknown = AudioDeviceID(kAudioObjectUnknown)

    let deviceID: AudioDeviceID
    private let aggregateUID: String
    let microphoneID: AudioDeviceID
    let publicMicID: AudioDeviceID
    let feederID: AudioDeviceID
    let microphoneUID: String
    let microphoneName: String
    let sampleRate: Double
    let streamIDs: [AudioStreamID]
    let micChannels: [HALChannel]
    let leftOutput: HALChannel
    let rightOutput: HALChannel
    private var closed = false

    private init(aggregate: AudioDeviceID, aggregateUID: String, mic: AudioDeviceID, uid: String, name: String,
                 feeder: AudioDeviceID, publicMic: AudioDeviceID, format: Format) {
        deviceID = aggregate
        self.aggregateUID = aggregateUID
        microphoneID = mic
        microphoneUID = uid
        microphoneName = name
        publicMicID = publicMic
        feederID = feeder
        sampleRate = format.rate
        streamIDs = format.streamIDs
        micChannels = format.inputs
        leftOutput = format.outputs[0]
        rightOutput = format.outputs[1]
    }

    private static func builtInMicUID() throws -> String {
        let standardUID = "BuiltInMicrophoneDevice"
        let standard = try HAL.device(for: standardUID)
        if standard != unknown,
           try HAL.value(standard, kAudioDevicePropertyTransportType, initial: UInt32(0)) == kAudioDeviceTransportTypeBuiltIn,
           try HAL.bufferWidths(standard, HAL.input).contains(where: { $0 > 0 }) {
            return standardUID
        }
        let devices = try HAL.array(HAL.system, kAudioHardwarePropertyDevices, initial: AudioDeviceID(0))
        for device in devices {
            guard (try? HAL.value(device, kAudioDevicePropertyTransportType, initial: UInt32(0))) == kAudioDeviceTransportTypeBuiltIn,
                  let streams = try? HAL.array(device, kAudioDevicePropertyStreams, HAL.input, initial: AudioStreamID(0)),
                  streams.contains(where: {
                      (try? HAL.value($0, kAudioStreamPropertyTerminalType, initial: UInt32(0))) == kAudioStreamTerminalTypeMicrophone
                  }) else { continue }
            return try HAL.object(device, kAudioDevicePropertyDeviceUID, as: String.self)
        }
        throw RouteError("Built-in MacBook microphone unavailable. Open the lid, check Sound → Input, then press Retry.")
    }

    static func endpointIDs() -> [AudioDeviceID] {
        let microphone = try? HAL.device(for: builtInMicUID())
        let feeder = try? HAL.device(for: feederUID)
        let publicMic = try? HAL.device(for: publicUID)
        return [microphone, feeder, publicMic].compactMap { $0 }.filter { $0 != unknown }
    }

    static func open() throws -> HALRoute {
        let uid = try builtInMicUID()
        let mic = try HAL.device(for: uid)
        guard mic != unknown else { throw RouteError("Built-in microphone disconnected. Check Sound → Input and press Retry.") }
        let feeder = try HAL.device(for: feederUID)
        let publicMic = try HAL.device(for: publicUID)
        guard feeder != unknown, publicMic != unknown,
              try HAL.bufferWidths(publicMic, HAL.input).contains(where: { $0 > 0 }) else {
            throw RouteError("RadioMic Microphone unavailable. Install the RadioMic package, restart your Mac, then press Retry.")
        }
        let micName = try HAL.object(mic, kAudioObjectPropertyName, as: String.self)
        let members: [[String: Any]] = [
            [kAudioSubDeviceUIDKey: uid],
            [kAudioSubDeviceUIDKey: feederUID, kAudioSubDeviceDriftCompensationKey: 1]
        ]
        let aggregateUID = "RadioMic.private.\(UUID().uuidString)"
        let composition: [String: Any] = [
            kAudioAggregateDeviceUIDKey: aggregateUID,
            kAudioAggregateDeviceNameKey: "RadioMic private route",
            kAudioAggregateDeviceIsPrivateKey: 1,
            // A stacked (multi-output) device can drop input-only members.
            kAudioAggregateDeviceIsStackedKey: 0,
            kAudioAggregateDeviceMainSubDeviceKey: uid,
            kAudioAggregateDeviceSubDeviceListKey: members
        ]
        var aggregate = unknown
        try HAL.check(AudioHardwareCreateAggregateDevice(composition as CFDictionary, &aggregate), "Creating private audio route")
        do {
            // HAL publishes aggregate membership, streams and rate changes asynchronously.
            _ = try waitUntilReady {
                try checkMembership(aggregate, micUID: uid)
            }
            if HAL.supports48kHz(mic), HAL.supports48kHz(feeder) {
                prefer48kHz(aggregate)
            }
            let format = try waitUntilReady {
                try Format(aggregate: aggregate, mic: mic, micUID: uid, feeder: feeder)
            }
            return HALRoute(aggregate: aggregate, aggregateUID: aggregateUID, mic: mic, uid: uid,
                            name: micName, feeder: feeder, publicMic: publicMic, format: format)
        } catch {
            _ = destroy(aggregate, uid: aggregateUID)
            throw error
        }
    }

    func validate() throws {
        guard !closed,
              try HAL.device(for: aggregateUID) == deviceID,
              try HAL.device(for: microphoneUID) == microphoneID,
              try HAL.device(for: Self.feederUID) == feederID,
              try HAL.device(for: Self.publicUID) == publicMicID else {
            throw RouteError("Audio device replaced or removed. Reconnect the device and restart processing.")
        }
        for device in [deviceID, microphoneID, feederID, publicMicID] {
            guard try HAL.value(device, kAudioDevicePropertyDeviceIsAlive, initial: UInt32(0)) != 0 else {
                throw RouteError("Audio device offline. Check Audio MIDI Setup and restart processing.")
            }
        }
        let format = try Format(aggregate: deviceID, mic: microphoneID, micUID: microphoneUID, feeder: feederID)
        guard format.rate == sampleRate, format.streamIDs == streamIDs,
              format.inputs == micChannels, format.outputs == [leftOutput, rightOutput] else {
            throw RouteError("Sample rate or channel layout changed. Restart processing to use the new format.")
        }
    }

    @discardableResult
    func close() -> Bool {
        guard !closed else { return true }
        closed = Self.destroy(deviceID, uid: aggregateUID)
        return closed
    }

    private static func destroy(_ id: AudioDeviceID, uid: String) -> Bool {
        // HAL can recycle runtime IDs after a device or audio service restart.
        guard let current = try? HAL.device(for: uid) else { return false }
        guard current == id else { return true }
        let status = AudioHardwareDestroyAggregateDevice(id)
        return [noErr, kAudioHardwareBadObjectError, kAudioHardwareBadDeviceError].contains(status)
    }

    deinit { close() }

    private static func waitUntilReady<T>(_ read: () throws -> T) throws -> T {
        let deadline = ProcessInfo.processInfo.systemUptime + 1.2
        while true {
            do { return try read() }
            catch {
                guard ProcessInfo.processInfo.systemUptime < deadline else { throw error }
                Thread.sleep(forTimeInterval: 0.025)
            }
        }
    }

    private static func prefer48kHz(_ aggregate: AudioDeviceID) {
        let selector = kAudioDevicePropertyNominalSampleRate
        guard (try? HAL.value(aggregate, selector, initial: Double(0))) != 48_000 else { return }
        var property = HAL.address(selector)
        var rate: Double = 48_000
        guard AudioObjectSetPropertyData(aggregate, &property, 0, nil, UInt32(MemoryLayout<Double>.size), &rate) == noErr else {
            return // A device already in use may require its current rate.
        }
        let deadline = ProcessInfo.processInfo.systemUptime + 0.5
        while (try? HAL.value(aggregate, selector, initial: Double(0))) != 48_000,
              ProcessInfo.processInfo.systemUptime < deadline {
            Thread.sleep(forTimeInterval: 0.025)
        }
    }

    private static func checkMembership(_ aggregate: AudioDeviceID, micUID: String) throws -> [String] {
        // FullSubDeviceList order defines each member's channel positions; ActiveSubDeviceList
        // contains subdevice object IDs, which can differ from the physical device IDs.
        let order = try HAL.object(aggregate, kAudioAggregateDevicePropertyFullSubDeviceList, as: [String].self)
        let active = try HAL.array(aggregate, kAudioAggregateDevicePropertyActiveSubDeviceList, initial: AudioObjectID(0))
        let activeUIDs = try active.map { try HAL.object($0, kAudioDevicePropertyDeviceUID, as: String.self) }
        guard order.count == 2, Set(order) == Set([micUID, feederUID]), Set(activeUIDs) == Set(order) else {
            throw RouteError("Private route is missing a device. Check the built-in microphone and RadioMic Microphone in Audio MIDI Setup.")
        }
        let clock = try HAL.object(aggregate, kAudioAggregateDevicePropertyMainSubDevice, as: String.self)
        guard clock == micUID else { throw RouteError("Built-in microphone clock unavailable. Press Retry to rebuild the route.") }
        // ActiveSubDeviceList can return physical device IDs without drift properties.
        // The aggregate's live composition reports each member's synchronization settings.
        let composition = try HAL.object(aggregate, kAudioAggregateDevicePropertyComposition, as: [String: Any].self)
        let members = composition[kAudioAggregateDeviceSubDeviceListKey] as? [[String: Any]]
        let sink = members?.first { $0[kAudioSubDeviceUIDKey] as? String == feederUID }
        guard (sink?[kAudioSubDeviceDriftCompensationKey] as? NSNumber)?.boolValue == true else {
            throw RouteError("RadioMic feeder clock synchronization unavailable. Press Retry to rebuild the route.")
        }
        return order
    }

    private struct Format {
        let rate: Double
        let streamIDs: [AudioStreamID]
        let inputs: [HALChannel]
        let outputs: [HALChannel]

        init(aggregate: AudioDeviceID, mic: AudioDeviceID, micUID: String, feeder: AudioDeviceID) throws {
            let order = try HALRoute.checkMembership(aggregate, micUID: micUID)
            rate = try HAL.value(aggregate, kAudioDevicePropertyNominalSampleRate, initial: Double(0))
            guard rate == 48_000 else {
                throw RouteError("Unsupported audio rate. Choose 48 kHz in Audio MIDI Setup and press Retry.")
            }
            let inputStreams = try HAL.array(aggregate, kAudioDevicePropertyStreams, HAL.input, initial: AudioStreamID(0))
            let outputStreams = try HAL.array(aggregate, kAudioDevicePropertyStreams, HAL.output, initial: AudioStreamID(0))
            streamIDs = inputStreams + outputStreams
            func mappedChannels(_ target: String, scope: AudioObjectPropertyScope, rate: Double, streams: [AudioStreamID]) throws -> [HALChannel] {
                let aggregateChannels = try Self.channels(aggregate, scope, rate, streams)
                var start = 0
                var result: [HALChannel] = []
                for uid in order {
                    let device = uid == micUID ? mic : feeder
                    let count = try HAL.bufferWidths(device, scope).reduce(0, +)
                    guard start + count <= aggregateChannels.count else { throw Self.layoutError }
                    if uid == target { result = Array(aggregateChannels[start..<(start + count)]) }
                    start += count
                }
                guard start == aggregateChannels.count else { throw Self.layoutError }
                return result
            }
            inputs = try mappedChannels(micUID, scope: HAL.input, rate: rate, streams: inputStreams)
            outputs = try mappedChannels(HALRoute.feederUID, scope: HAL.output, rate: rate, streams: outputStreams)
            guard !inputs.isEmpty, outputs.count == 2 else { throw Self.layoutError }
        }

        private static var layoutError: RouteError {
            RouteError("Channel layout unavailable. Check that RadioMic Microphone and the built-in microphone are enabled in Audio MIDI Setup, then press Retry.")
        }

        private static func channels(_ device: AudioDeviceID, _ scope: AudioObjectPropertyScope, _ rate: Double,
                                     _ streams: [AudioStreamID]) throws -> [HALChannel] {
            let widths = try HAL.bufferWidths(device, scope)
            var byDeviceChannel: [Int: HALChannel] = [:]
            var buffer = 0
            for stream in streams {
                let first = try HAL.value(stream, kAudioStreamPropertyStartingChannel, initial: UInt32(0))
                let format = try HAL.value(stream, kAudioStreamPropertyVirtualFormat, initial: AudioStreamBasicDescription())
                let count = Int(format.mChannelsPerFrame)
                let planar = format.mFormatFlags & kAudioFormatFlagIsNonInterleaved != 0
                let stride = planar ? 1 : count
                guard first > 0, count > 0,
                      format.mSampleRate == rate, format.mFormatID == kAudioFormatLinearPCM,
                      format.mFormatFlags & kAudioFormatFlagIsFloat != 0,
                      format.mFormatFlags & kAudioFormatFlagIsBigEndian == 0,
                      format.mBitsPerChannel == 32, format.mBytesPerFrame == stride * 4 else {
                    throw RouteError("Unsupported stream format. Select a matching rate such as 48 kHz for both devices in Audio MIDI Setup.")
                }
                for local in 0..<count {
                    let index = buffer + (planar ? local : 0)
                    guard index < widths.count, widths[index] == stride else { throw layoutError }
                    let channel = HALChannel(bufferIndex: index, channelIndex: local % stride, channelsInBuffer: stride)
                    guard byDeviceChannel.updateValue(channel, forKey: Int(first) - 1 + local) == nil else { throw layoutError }
                }
                buffer += planar ? count : 1
            }
            guard buffer == widths.count else { throw layoutError }
            return try (0..<byDeviceChannel.count).map {
                guard let channel = byDeviceChannel[$0] else { throw layoutError }
                return channel
            }
        }
    }
}
