import CoreAudio
import Foundation

@main
struct RouteProbe {
    static func main() {
        do { try checkRoute() }
        catch {
            FileHandle.standardError.write(Data((error.localizedDescription + "\n").utf8))
            exit(1)
        }
    }

    private static func checkRoute() throws {
        let route = try HALRoute.open()
        defer { route.close() }
        try route.validate()
        print("Active private aggregate: \(route.microphoneName) → RadioMic feeder at \(route.sampleRate) Hz")
        guard route.close(), try HAL.device(for: "local.radiomic.microphone") == route.publicMicID else {
            throw RouteError("Teardown failed or public microphone disappeared.")
        }
    }
}
