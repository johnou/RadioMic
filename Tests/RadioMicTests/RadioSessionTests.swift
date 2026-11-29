import AVFoundation
import XCTest
@testable import RadioMic

private final class FakeEngine: AudioRouting {
    var starts: [RadioSettings] = []
    var updates: [RadioSettings] = []
    var stops = 0
    var valid = true
    var driverPresent = true

    func start(sensitivityDB: Float, silenceMS: Int, clickEnabled: Bool) throws -> String {
        starts.append(RadioSettings(sensitivityDB: sensitivityDB, silenceMS: silenceMS, clickEnabled: clickEnabled))
        guard driverPresent else { throw RouteError("RadioMic Microphone missing. Install RadioMic Microphone.") }
        return "Built-in microphone → RadioMic Microphone"
    }
    func update(sensitivityDB: Float, silenceMS: Int, clickEnabled: Bool) {
        updates.append(RadioSettings(sensitivityDB: sensitivityDB, silenceMS: silenceMS, clickEnabled: clickEnabled))
    }
    func revalidate() -> Bool { valid }
    func stop() { stops += 1 }
}

final class RadioSessionTests: XCTestCase {
    private let queue = DispatchQueue(label: "RadioMicTests.route")

    func testDeniedPermissionExplainsRecoveryAndNeverOpensMic() {
        let engine = FakeEngine()
        var access = AVAuthorizationStatus.denied
        var events: [RouteStatus] = []
        let session = RadioSession(queue: queue, makeEngine: { _ in engine }, permission: { access },
                                   requestPermission: { _ in XCTFail("Repeated permission prompt") },
                                   publish: { events.append($0) })
        queue.sync {
            session.start(RadioSettings())
            guard case let .denied(reason) = events.last else { return XCTFail("Expected denied status") }
            XCTAssertTrue(reason.contains("Privacy & Security → Microphone"))
            XCTAssertTrue(engine.starts.isEmpty)
            access = .authorized
            session.start(RadioSettings())
            XCTAssertEqual(engine.starts.count, 1)
        }
    }

    func testStopIgnoresPendingPermissionGrant() {
        let engine = FakeEngine()
        var reply: ((Bool) -> Void)?
        var events: [RouteStatus] = []
        let session = RadioSession(queue: queue, makeEngine: { _ in engine }, permission: { .notDetermined },
                                   requestPermission: { reply = $0 }, publish: { events.append($0) })
        queue.sync {
            session.start(RadioSettings())
            XCTAssertEqual(events.last, .requestingPermission)
            session.stop()
        }
        reply?(true)
        queue.sync {
            XCTAssertEqual(events.last, .stopped)
            XCTAssertTrue(engine.starts.isEmpty)
        }
    }

    func testSleepWakeAndStopStartReleaseMicAndReuseControls() {
        let engine = FakeEngine()
        var events: [RouteStatus] = []
        let session = RadioSession(queue: queue, makeEngine: { _ in engine }, permission: { .authorized },
                                   publish: { events.append($0) })
        queue.sync {
            let adjusted = RadioSettings(sensitivityDB: -48, silenceMS: 750, clickEnabled: false)
            session.start(RadioSettings())
            session.update(adjusted)
            XCTAssertEqual(engine.updates, [adjusted])
            session.willSleep()
            XCTAssertEqual(events.last, .sleeping)
            XCTAssertEqual(engine.stops, 1)
            session.didWake()
            XCTAssertEqual(engine.starts, [RadioSettings(), adjusted])
            session.stop()
            session.willSleep()
            session.didWake()
            XCTAssertEqual(events.last, .stopped)
            XCTAssertEqual(engine.starts.count, 2)
            session.start(adjusted)
            XCTAssertEqual(engine.starts.last, adjusted)
            XCTAssertEqual(engine.starts.count, 3)
        }
    }

    func testDeviceRemovalAndArrivalRebuildRouteWithoutManualStart() {
        let engine = FakeEngine()
        let missing = expectation(description: "Show missing device")
        let recovered = expectation(description: "Run after device returns")
        var notify: (() -> Void)?
        let session = RadioSession(queue: queue, makeEngine: { notify = $0; return engine }, permission: { .authorized }) {
            switch $0 {
            case let .waiting(reason):
                XCTAssertTrue(reason.contains("RadioMic Microphone"))
                missing.fulfill()
            case .running where engine.starts.count == 3:
                recovered.fulfill()
            default: break
            }
        }
        queue.sync {
            session.start(RadioSettings())
            session.checkRoute()
            XCTAssertEqual(engine.starts.count, 1)
            engine.valid = false
            engine.driverPresent = false
        }
        notify?()
        wait(for: [missing], timeout: 3)
        queue.sync {
            engine.driverPresent = true
            engine.valid = true
        }
        notify?()
        wait(for: [recovered], timeout: 3)
        queue.sync { session.stop() }
    }
}
