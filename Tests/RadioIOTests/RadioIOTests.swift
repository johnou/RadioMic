import CoreAudio
import RadioIO
import XCTest

private final class BufferList {
    let list: UnsafeMutableAudioBufferListPointer
    let storage: [UnsafeMutableBufferPointer<Float>]

    init(channels: [Int], frames: Int) {
        list = AudioBufferList.allocate(maximumBuffers: channels.count)
        storage = channels.map { width in
            let samples = UnsafeMutableBufferPointer<Float>.allocate(capacity: width * frames)
            samples.initialize(repeating: 0)
            return samples
        }
        for (i, channelCount) in channels.enumerated() {
            list[i] = AudioBuffer(mNumberChannels: UInt32(channelCount),
                                  mDataByteSize: UInt32(storage[i].count * MemoryLayout<Float>.stride),
                                  mData: storage[i].baseAddress)
        }
    }

    deinit {
        for samples in storage { samples.deallocate() }
        free(list.unsafeMutablePointer)
    }
}

final class RadioIOTests: XCTestCase {
    private let mic = [RadioChannel(bufferIndex: 1, channelIndex: 0, channelsInBuffer: 2),
                       RadioChannel(bufferIndex: 1, channelIndex: 1, channelsInBuffer: 2)]
    private let left = RadioChannel(bufferIndex: 1, channelIndex: 1, channelsInBuffer: 2)
    private let right = RadioChannel(bufferIndex: 2, channelIndex: 0, channelsInBuffer: 1)

    private func render(_ context: OpaquePointer, frames: Int, start: Int?, micSignal: Float,
                        otherSignal: Float = 0, unplugged: Bool = false) -> BufferList {
        let input = BufferList(channels: [2, 2], frames: frames)
        let output = BufferList(channels: [1, 2, 1], frames: frames)
        for frame in 0..<frames {
            let sample = Float(sin(Double(frame + (start ?? 0)) * 0.13))
            input.storage[0][frame * 2] = otherSignal * sample
            input.storage[0][frame * 2 + 1] = otherSignal * sample
            input.storage[1][frame * 2] = micSignal * sample
            input.storage[1][frame * 2 + 1] = micSignal * sample * 0.5
        }
        if unplugged { input.list[1].mData = nil }
        var inputTime = AudioTimeStamp()
        if let start {
            inputTime.mFlags = .sampleTimeValid
            inputTime.mSampleTime = Double(start)
        }
        var now = AudioTimeStamp()
        var outputTime = AudioTimeStamp()
        XCTAssertEqual(RadioIOCallback(0, &now, input.list.unsafePointer, &inputTime,
                                       output.list.unsafeMutablePointer, &outputTime,
                                       UnsafeMutableRawPointer(context)), noErr)
        return output
    }

    func testMapsMicOnlyToBothSelectedChannelsUsingActualBlockLengths() throws {
        let io = try XCTUnwrap(RadioIOCreate(48_000, mic, UInt32(mic.count), left, right))
        let monoReference = try XCTUnwrap(RadioIOCreate(48_000, mic, 1, left, right))
        defer { RadioIODestroy(io) }
        defer { RadioIODestroy(monoReference) }
        var position = 0
        let idle = render(io, frames: 937, start: position, micSignal: 0, otherSignal: 0.7)
        XCTAssertTrue(idle.storage.allSatisfy { $0.allSatisfy { $0 == 0 } })
        position += 937
        for frames in [1, 73, 512, 127, 1025] {
            let output = render(io, frames: frames, start: position, micSignal: 0.2, otherSignal: 0.9)
            // Input channels carry 0.2 and 0.1, so the reference captures 0.15.
            let reference = render(monoReference, frames: frames, start: position, micSignal: 0.15)
            XCTAssertTrue(output.storage[0].allSatisfy { $0 == 0 })
            XCTAssertTrue(output.storage[2].contains { $0 != 0 })
            for frame in 0..<frames {
                XCTAssertEqual(output.storage[1][2 * frame], 0)
                XCTAssertEqual(output.storage[1][2 * frame + 1], output.storage[2][frame])
                XCTAssertEqual(output.storage[2][frame], reference.storage[2][frame], accuracy: 0.000001)
            }
            position += frames
        }
    }

    func testPhraseWithMidPhrasePauseProducesSameClickAcrossBlockSizes() throws {
        func phrase(blocks: [Int]) throws -> [Float] {
            let io = try XCTUnwrap(RadioIOCreate(48_000, mic, UInt32(mic.count), left, right))
            defer { RadioIODestroy(io) }
            var samples: [Float] = []
            var block = 0
            for (frames, signal): (Int, Float) in [(9_600, 0.2), (9_600, 0), (9_600, 0.2), (33_600, 0)] {
                let end = samples.count + frames
                while samples.count < end {
                    let size = min(blocks[block % blocks.count], end - samples.count)
                    let output = render(io, frames: size, start: samples.count, micSignal: signal, otherSignal: 0.7)
                    samples.append(contentsOf: output.storage[2])
                    block += 1
                }
            }
            return samples
        }
        let irregular = try phrase(blocks: [1, 63, 257, 1024])
        XCTAssertEqual(irregular, try phrase(blocks: [480]))
        XCTAssertTrue(irregular[12_000..<19_200].allSatisfy { abs($0) < 0.000001 })
        XCTAssertTrue(irregular[50_400..<54_000].contains { abs($0) > 0.01 })
        XCTAssertTrue(irregular[55_000...].allSatisfy { abs($0) < 0.000001 })
    }

    func testDiscontinuitiesDiscardArmedClicks() throws {
        for disruption in ["missing buffer", "timestamp jump", "missing timestamp", "pause and resume"] {
            let io = try XCTUnwrap(RadioIOCreate(48_000, mic, UInt32(mic.count), left, right))
            defer { RadioIODestroy(io) }
            _ = render(io, frames: 4_800, start: 0, micSignal: 0.4)
            var next = 4_800
            switch disruption {
            case "missing buffer":
                _ = render(io, frames: 128, start: next, micSignal: 0, unplugged: true)
                next += 128
            case "timestamp jump": next += 48_000
            case "missing timestamp":
                _ = render(io, frames: 128, start: nil, micSignal: 0)
                next += 48_000
            default:
                RadioIOSetPaused(io, true)
                RadioIOSetPaused(io, false)
            }
            let silence = render(io, frames: 30_000, start: next, micSignal: 0)
            XCTAssertTrue(silence.storage[2].allSatisfy { $0 == 0 }, disruption)
        }
    }
}
