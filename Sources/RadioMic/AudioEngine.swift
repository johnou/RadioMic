import CoreAudio
import Foundation
import RadioIO

// RadioSession serializes public calls. HAL notifications use a separate queue so they
// can silence an invalid route even while a Start or Stop operation is in progress.
final class AudioEngine {
    private let notifications: RouteNotifications
    private var route: HALRoute?
    private var io: OpaquePointer?
    private var procID: AudioDeviceIOProcID?
    private var started = false

    init(onRouteChange: @escaping () -> Void) {
        notifications = RouteNotifications(changed: onRouteChange)
    }

    func start(sensitivityDB: Float, silenceMS: Int, clickEnabled: Bool) throws -> String {
        stop()
        try notifications.watchSystem()
        let route = try HALRoute.open()
        self.route = route
        do {
            let mic = route.micChannels.map(\.radioChannel)
            guard let context = RadioIOCreate(route.sampleRate, mic, UInt32(mic.count),
                                              route.leftOutput.radioChannel, route.rightOutput.radioChannel) else {
                throw RouteError("Could not prepare the audio processor. Check the sample rate in Audio MIDI Setup and press Retry.")
            }
            io = context
            RadioIOSetPaused(context, true)
            update(sensitivityDB: sensitivityDB, silenceMS: silenceMS, clickEnabled: clickEnabled)
            try HAL.check(AudioDeviceCreateIOProcID(route.deviceID, RadioIOCallback,
                                                    UnsafeMutableRawPointer(context), &procID),
                          "Registering the audio callback")
            guard let procID else { throw RouteError("Audio callback unavailable. Press Retry.") }
            try notifications.watchRoute(route, context: context)
            try HAL.check(AudioDeviceStart(route.deviceID, procID), "Starting audio")
            started = true
            try notifications.validateAndResume(route)
            let rate = (route.sampleRate / 1000).formatted(.number.precision(.fractionLength(0...3)))
            return "\(route.microphoneName) → RadioMic Microphone · \(rate) kHz"
        } catch {
            stop()
            throw error
        }
    }

    func update(sensitivityDB: Float, silenceMS: Int, clickEnabled: Bool) {
        guard let io else { return }
        RadioIOSetControls(io, sensitivityDB, UInt32(clamping: silenceMS), clickEnabled)
    }

    func revalidate() -> Bool {
        guard started, let route else { return false }
        do {
            try notifications.validateAndResume(route)
            return true
        } catch {
            return false
        }
    }

    func stop() {
        notifications.unwatchRoute()
        if let procID, let route {
            if started { AudioDeviceStop(route.deviceID, procID) }
            AudioDeviceDestroyIOProcID(route.deviceID, procID)
        }
        started = false
        procID = nil
        if let route { RetiredRoute(route: route, context: io).release() }
        route = nil
        io = nil
    }

    deinit { stop() }
}

// HAL can be temporarily unavailable during sleep or a service restart. Keep the
// muted clientData alive until HAL confirms that its private device is gone.
private final class RetiredRoute {
    let route: HALRoute
    let context: OpaquePointer?

    init(route: HALRoute, context: OpaquePointer?) {
        self.route = route
        self.context = context
    }

    func release() {
        if route.close() {
            RadioIODestroy(context)
        } else {
            DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + 1) { self.release() }
        }
    }
}

private extension HALChannel {
    var radioChannel: RadioChannel {
        RadioChannel(bufferIndex: UInt32(bufferIndex), channelIndex: UInt32(channelIndex),
                     channelsInBuffer: UInt32(channelsInBuffer))
    }
}
