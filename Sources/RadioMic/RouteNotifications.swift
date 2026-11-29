import CoreAudio
import Foundation
import RadioIO

private final class PropertyListener {
    private var token: OpaquePointer?

    init(_ object: AudioObjectID, _ address: AudioObjectPropertyAddress, queue: DispatchQueue,
         receive: @escaping () -> Void) throws {
        try HAL.check(RadioListenerCreate(object, address, queue, { _, _ in receive() }, &token),
                      "Watching audio devices")
    }

    deinit { RadioListenerDestroy(token) }
}

final class RouteNotifications {
    private let queue = DispatchQueue(label: "RadioMic.HAL-notifications")
    private let changed: () -> Void
    private var systemListeners: [PropertyListener] = []
    private var routeListeners: [PropertyListener] = []
    private var endpointIDs: [AudioDeviceID] = []
    private var context: OpaquePointer?
    private var routeGeneration: UInt64 = 0
    private var serviceRestarted = false
    private var announced = false

    init(changed: @escaping () -> Void) {
        self.changed = changed
    }

    func watchSystem() throws {
        try queue.sync {
            if serviceRestarted {
                systemListeners.removeAll()
                serviceRestarted = false
            }
            guard systemListeners.isEmpty else { return }
            let devices = try PropertyListener(HAL.system, HAL.address(kAudioHardwarePropertyDevices),
                                               queue: queue) { [weak self] in
                guard let self else { return }
                let current = HALRoute.endpointIDs()
                // App-owned aggregate creation/destruction must never trigger a restart loop.
                guard current != self.endpointIDs else { return }
                self.endpointIDs = current
                self.suspend()
                self.changed()
            }
            let restart = try PropertyListener(HAL.system, HAL.address(kAudioHardwarePropertyServiceRestarted),
                                               queue: queue) { [weak self] in
                guard let self else { return }
                self.serviceRestarted = true
                self.suspend()
                self.changed()
            }
            systemListeners = [devices, restart]
            endpointIDs = HALRoute.endpointIDs()
        }
    }

    func watchRoute(_ route: HALRoute, context: OpaquePointer) throws {
        try queue.sync {
            self.context = context
            let generation = routeGeneration
            let receive = { [weak self] in
                guard let self, self.routeGeneration == generation else { return }
                self.suspend()
                if self.announced { self.changed() }
            }
            func listen(_ object: AudioObjectID, _ selector: AudioObjectPropertySelector,
                        _ scope: AudioObjectPropertyScope = HAL.global) throws {
                let listener = try PropertyListener(object, HAL.address(selector, scope), queue: queue, receive: receive)
                routeListeners.append(listener)
            }
            for device in [route.deviceID, route.microphoneID, route.feederID, route.publicMicID] {
                try listen(device, kAudioDevicePropertyDeviceIsAlive)
                try listen(device, kAudioDevicePropertyNominalSampleRate)
            }
            try listen(route.deviceID, kAudioAggregateDevicePropertyActiveSubDeviceList)
            try listen(route.deviceID, kAudioAggregateDevicePropertyFullSubDeviceList)
            try listen(route.deviceID, kAudioAggregateDevicePropertyMainSubDevice)
            try listen(route.deviceID, kAudioAggregateDevicePropertyComposition)
            for scope in [HAL.input, HAL.output] {
                try listen(route.deviceID, kAudioDevicePropertyStreamConfiguration, scope)
                try listen(route.deviceID, kAudioDevicePropertyStreams, scope)
            }
            for stream in route.streamIDs {
                try listen(stream, kAudioStreamPropertyVirtualFormat)
                try listen(stream, kAudioStreamPropertyStartingChannel)
            }
        }
    }

    func validateAndResume(_ route: HALRoute) throws {
        try queue.sync {
            guard !serviceRestarted, let context else {
                throw RouteError("Core Audio restarted. Reconnect both audio devices and press Retry.")
            }
            try route.validate()
            RadioIOSetPaused(context, false)
            announced = true
        }
    }

    func unwatchRoute() {
        queue.sync {
            suspend()
            routeGeneration &+= 1
            announced = false
            context = nil
            routeListeners.removeAll()
        }
    }

    private func suspend() {
        if let context { RadioIOSetPaused(context, true) }
    }
}
