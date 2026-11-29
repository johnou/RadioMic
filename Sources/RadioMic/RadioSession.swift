import AVFoundation
import Foundation

struct RadioSettings: Equatable {
    var sensitivityDB: Float = -42
    var silenceMS = 450
    var clickEnabled = true
}

enum RouteStatus: Equatable {
    case stopped, requestingPermission, connecting, sleeping
    case running(String), waiting(String), denied(String)

    var canStop: Bool {
        switch self {
        case .stopped, .denied: return false
        default: return true
        }
    }
}

protocol AudioRouting: AnyObject {
    func start(sensitivityDB: Float, silenceMS: Int, clickEnabled: Bool) throws -> String
    func update(sensitivityDB: Float, silenceMS: Int, clickEnabled: Bool)
    func revalidate() -> Bool
    func stop()
}

extension AudioEngine: AudioRouting {}

// All entry points and HAL operations run on one serial queue. Permission completions and
// HAL notifications can arrive on other queues and are handed back before touching state.
final class RadioSession {
    private let queue: DispatchQueue
    private let makeEngine: (@escaping () -> Void) -> AudioRouting
    private let permission: () -> AVAuthorizationStatus
    private let requestPermission: (@escaping (Bool) -> Void) -> Void
    private let publish: (RouteStatus) -> Void
    private var engine: AudioRouting?
    private var settings = RadioSettings()
    private var status = RouteStatus.stopped {
        didSet { if oldValue != status { publish(status) } }
    }
    private var sleeping = false
    private var permissionGeneration = 0
    private var routeCheck: DispatchWorkItem?

    init(queue: DispatchQueue,
         makeEngine: @escaping (@escaping () -> Void) -> AudioRouting = { AudioEngine(onRouteChange: $0) },
         permission: @escaping () -> AVAuthorizationStatus = { AVCaptureDevice.authorizationStatus(for: .audio) },
         requestPermission: @escaping (@escaping (Bool) -> Void) -> Void = {
             AVCaptureDevice.requestAccess(for: .audio, completionHandler: $0)
         },
         publish: @escaping (RouteStatus) -> Void) {
        self.queue = queue
        self.makeEngine = makeEngine
        self.permission = permission
        self.requestPermission = requestPermission
        self.publish = publish
    }

    func start(_ settings: RadioSettings) {
        self.settings = settings
        guard !sleeping, status != .requestingPermission else { return }
        if case .running = status { return }
        switch permission() {
        case .authorized:
            connect()
        case .notDetermined:
            status = .requestingPermission
            permissionGeneration += 1
            let generation = permissionGeneration
            requestPermission { [weak self] granted in
                guard let self else { return }
                self.queue.async {
                    guard self.permissionGeneration == generation, self.status == .requestingPermission else { return }
                    if granted { self.connect() } else { self.permissionDenied() }
                }
            }
        case .restricted:
            status = .denied("Microphone access is restricted. Ask your Mac administrator to allow RadioMic.")
        default:
            permissionDenied()
        }
    }

    private func permissionDenied() {
        status = .denied("Allow RadioMic in System Settings → Privacy & Security → Microphone, then press Start.")
    }

    private func connect() {
        status = .connecting
        let engine = self.engine ?? makeEngine { [weak self] in
            guard let self else { return }
            self.queue.async { self.scheduleRouteCheck() }
        }
        self.engine = engine
        do {
            let summary = try engine.start(sensitivityDB: settings.sensitivityDB, silenceMS: settings.silenceMS,
                                           clickEnabled: settings.clickEnabled)
            status = .running(summary)
        } catch {
            engine.stop()
            status = .waiting(error.localizedDescription)
        }
    }

    private func scheduleRouteCheck() {
        guard !sleeping, status.canStop, status != .requestingPermission, routeCheck == nil else { return }
        let check = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.routeCheck = nil
            self.checkRoute()
        }
        routeCheck = check
        queue.asyncAfter(deadline: .now() + .milliseconds(120), execute: check)
    }

    func checkRoute() {
        switch status {
        case .running:
            if permission() == .authorized, engine?.revalidate() == true { return }
            engine?.stop()
            status = .connecting
        case .waiting:
            break
        default:
            return
        }
        start(settings)
    }

    func update(_ settings: RadioSettings) {
        self.settings = settings
        if case .running = status {
            engine?.update(sensitivityDB: settings.sensitivityDB, silenceMS: settings.silenceMS,
                           clickEnabled: settings.clickEnabled)
        }
    }

    func stop() {
        releaseRoute()
        status = .stopped
    }

    private func releaseRoute() {
        permissionGeneration += 1
        routeCheck?.cancel()
        routeCheck = nil
        engine?.stop()
        engine = nil
    }

    func willSleep() {
        sleeping = true
        guard status.canStop else { return }
        releaseRoute()
        status = .sleeping
    }

    func didWake() {
        sleeping = false
        if status == .sleeping { start(settings) }
    }
}
