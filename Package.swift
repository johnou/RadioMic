// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "RadioMic",
    platforms: [.macOS(.v14)],
    products: [.executable(name: "RadioMic", targets: ["RadioMic"])],
    targets: [
        .target(name: "RadioDSP"),
        .target(name: "RadioIO", dependencies: ["RadioDSP"],
                linkerSettings: [.linkedFramework("CoreAudio")]),
        .executableTarget(name: "RadioMic", dependencies: ["RadioIO"]),
        .testTarget(name: "RadioDSPTests", dependencies: ["RadioDSP"]),
        .testTarget(name: "RadioIOTests", dependencies: ["RadioIO"]),
        .testTarget(name: "RadioMicTests", dependencies: ["RadioMic"])
    ]
)
