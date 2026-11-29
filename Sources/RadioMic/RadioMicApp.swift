import AppKit
import SwiftUI

@main
struct RadioMicApp: App {
    @NSApplicationDelegateAdaptor(RadioDelegate.self) private var delegate

    var body: some Scene {
        MenuBarExtra {
            RadioPanel(model: delegate.model)
        } label: {
            MenuIcon(model: delegate.model)
        }
        .menuBarExtraStyle(.window)
    }
}

final class RadioDelegate: NSObject, NSApplicationDelegate {
    let model = RadioModel()

    func applicationDidFinishLaunching(_ notification: Notification) {
        let center = NSWorkspace.shared.notificationCenter
        center.addObserver(self, selector: #selector(willSleep), name: NSWorkspace.willSleepNotification, object: nil)
        center.addObserver(self, selector: #selector(didWake), name: NSWorkspace.didWakeNotification, object: nil)
    }

    @objc private func willSleep() { model.willSleep() }
    @objc private func didWake() { model.didWake() }

    func applicationWillTerminate(_ notification: Notification) {
        NSWorkspace.shared.notificationCenter.removeObserver(self)
        model.shutdown()
    }
}

final class RadioModel: ObservableObject {
    @Published private(set) var status = RouteStatus.stopped
    @Published var settings: RadioSettings {
        didSet {
            let changed = settings
            let defaults = UserDefaults.standard
            defaults.set(changed.sensitivityDB, forKey: "sensitivityDB")
            defaults.set(changed.silenceMS, forKey: "silenceMS")
            defaults.set(changed.clickEnabled, forKey: "clickEnabled")
            queue.async { self.session.update(changed) }
        }
    }

    private let queue = DispatchQueue(label: "local.radiomic.route", qos: .userInitiated)
    private lazy var session = RadioSession(queue: queue) { [weak self] status in
        DispatchQueue.main.async { self?.status = status }
    }

    init() {
        let defaults = UserDefaults.standard
        let initial = RadioSettings()
        defaults.register(defaults: ["sensitivityDB": initial.sensitivityDB,
                                     "silenceMS": initial.silenceMS, "clickEnabled": initial.clickEnabled])
        settings = RadioSettings(sensitivityDB: min(-20, max(-60, defaults.float(forKey: "sensitivityDB"))),
                                 silenceMS: min(2000, max(100, defaults.integer(forKey: "silenceMS"))),
                                 clickEnabled: defaults.bool(forKey: "clickEnabled"))
    }

    func start() {
        let current = settings
        queue.async { self.session.start(current) }
    }
    func stop() { queue.async { self.session.stop() } }
    func retry() { queue.async { self.session.checkRoute() } }
    func willSleep() { queue.async { self.session.willSleep() } }
    func didWake() { queue.async { self.session.didWake() } }
    func shutdown() { queue.sync { session.stop() } }
}

private extension RouteStatus {
    var title: String {
        switch self {
        case .stopped: return "Stopped"
        case .requestingPermission: return "Waiting for microphone access"
        case .connecting: return "Connecting"
        case .sleeping: return "Paused for sleep"
        case .running: return "On air"
        case .waiting: return "Route unavailable"
        case .denied: return "Microphone access blocked"
        }
    }

    var detail: String? {
        switch self {
        case let .running(text), let .waiting(text), let .denied(text): return text
        default: return nil
        }
    }

    var icon: String {
        switch self {
        case .running: return "dot.radiowaves.left.and.right"
        case .waiting, .denied: return "exclamationmark.triangle"
        default: return "mic"
        }
    }
}

private struct MenuIcon: View {
    @ObservedObject var model: RadioModel
    var body: some View {
        Image(systemName: model.status.icon)
            .accessibilityLabel("RadioMic, " + model.status.title)
    }
}

private struct RadioPanel: View {
    @ObservedObject var model: RadioModel

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Text("RadioMic").font(.title3.bold())
                Spacer()
                Button(model.status.canStop ? "Stop" : "Start") {
                    if model.status.canStop { model.stop() } else { model.start() }
                }
                .buttonStyle(.borderedProminent)
            }

            VStack(alignment: .leading, spacing: 5) {
                Label(model.status.title, systemImage: model.status.icon).font(.headline)
                if let text = model.status.detail {
                    Text(text).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                }
                Text("Choose RadioMic Microphone as your call input.")
                    .font(.callout).foregroundStyle(.secondary)
                if case .waiting = model.status {
                    Button("Retry", action: model.retry)
                }
            }

            Divider()
            Toggle("End-of-talk click", isOn: $model.settings.clickEnabled).toggleStyle(.switch)

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text("Detection sensitivity")
                    Spacer()
                    Text("\(Int(model.settings.sensitivityDB)) dBFS").monospacedDigit().foregroundStyle(.secondary)
                }
                Slider(value: Binding(get: { -model.settings.sensitivityDB },
                                      set: { model.settings.sensitivityDB = -$0 }), in: 20...60, step: 1)
                    .accessibilityLabel("Detection sensitivity")
                    .accessibilityValue("\(Int(model.settings.sensitivityDB)) dBFS")
                    .help("Move right to detect quieter speech.")
            }
            Stepper(value: $model.settings.silenceMS, in: 100...2000, step: 50) {
                HStack {
                    Text("Silence interval")
                    Spacer()
                    Text("\(model.settings.silenceMS) ms").monospacedDigit().foregroundStyle(.secondary)
                }
            }
            Divider()
            HStack {
                Button("Sound Settings…") {
                    if let url = URL(string: "x-apple.systempreferences:com.apple.Sound-Settings.extension") {
                        NSWorkspace.shared.open(url)
                    }
                }
                Spacer()
                Button("Quit") { NSApp.terminate(nil) }.keyboardShortcut("q")
            }
        }
        .padding(16)
        .frame(width: 326)
    }
}
