import RadioDSP
import XCTest

final class RadioDSPTests: XCTestCase {
    private let unevenBlocks = [1, 257, 31, 1024, 7, 89]

    private func tone(_ seconds: Double, rate: Int, frequency: Double = 800, level: Double = 0.2) -> [Float] {
        (0..<Int((seconds * Double(rate)).rounded())).map {
            Float(level * cos(2 * .pi * frequency * Double($0) / Double(rate)))
        }
    }

    private func quiet(_ seconds: Double, rate: Int) -> [Float] {
        Array(repeating: 0, count: Int((seconds * Double(rate)).rounded()))
    }

    private func render(_ input: [Float], rate: Int, click: Bool = true,
                        threshold: Float = -42, silence: Double = 0.45, blocks: [Int]) throws -> [Float] {
        let dsp = try XCTUnwrap(RadioDSPCreate(Double(rate)))
        defer { RadioDSPDestroy(dsp) }
        if !click || threshold != -42 || silence != 0.45 {
            RadioDSPConfigure(dsp, click, threshold, silence)
        }
        var result = [Float](repeating: 0, count: input.count)
        var begin = 0
        var block = 0
        while begin < input.count {
            let end = min(input.count, begin + blocks[block % blocks.count])
            for i in begin..<end { result[i] = RadioDSPProcessSample(dsp, input[i]) }
            begin = end
            block += 1
        }
        return result
    }

    // Subtract identical filtered voice to locate emitted sound without depending on detector internals.
    private func releases(_ mix: [Float], voice: [Float], rate: Int) -> [ClosedRange<Int>] {
        var bursts: [ClosedRange<Int>] = []
        for i in mix.indices where abs(mix[i] - voice[i]) > 1e-7 {
            if let last = bursts.last, i - last.upperBound < rate / 200 {
                bursts[bursts.count - 1] = last.lowerBound...i
            } else {
                bursts.append(i...i)
            }
        }
        return bursts
    }

    func testShortPauseBelongsToOnePhraseAndReleaseTimingTracksSampleRate() throws {
        for rate in [44_100, 48_000, 96_000] {
            let phrase = tone(0.13, rate: rate) + quiet(0.2, rate: rate) + tone(0.17, rate: rate)
            let input = phrase + quiet(1.05, rate: rate)
            let mix = try render(input, rate: rate, blocks: unevenBlocks)
            XCTAssertEqual(mix, try render(input, rate: rate, blocks: [512]))
            let voice = try render(input, rate: rate, click: false, blocks: [97])
            let bursts = releases(mix, voice: voice, rate: rate)
            XCTAssertEqual(bursts.count, 1)
            let burst = try XCTUnwrap(bursts.first)
            let delay = Double(burst.lowerBound - phrase.count) / Double(rate)
            XCTAssertGreaterThanOrEqual(delay, 0.45)
            XCTAssertLessThan(delay, 0.456) // 5 ms rolling RMS window.
            XCTAssertEqual(Double(burst.count) / Double(rate), 0.060, accuracy: 0.001)
            XCTAssertLessThan(try XCTUnwrap(mix[burst].map(abs).max()), 0.08)
        }
    }

    func testTwoPhrasesYieldTwoCompleteClicksAndNeitherClickRearmsDetector() throws {
        let rate = 48_000
        let phrase = tone(0.20, rate: rate)
        let gap = quiet(0.72, rate: rate)
        let input = phrase + gap + phrase + quiet(2.1, rate: rate)
        let mix = try render(input, rate: rate, threshold: -60, blocks: unevenBlocks)
        let voice = try render(input, rate: rate, click: false, blocks: [1_000])
        let bursts = releases(mix, voice: voice, rate: rate)
        XCTAssertEqual(bursts.count, 2)
        for (burst, end) in zip(bursts, [phrase.count, phrase.count * 2 + gap.count]) {
            XCTAssertEqual(Double(burst.lowerBound - end) / Double(rate), 0.455, accuracy: 0.006)
            XCTAssertEqual(Double(burst.count) / Double(rate), 0.060, accuracy: 0.001)
        }
    }

    func testReleaseSwellsIntoBroadbandSquelchWithoutSustainedPitch() throws {
        for rate in [44_100, 48_000, 96_000] {
            let input = tone(0.15, rate: rate) + quiet(0.75, rate: rate)
            let mix = try render(input, rate: rate, blocks: unevenBlocks)
            let voice = try render(input, rate: rate, click: false, blocks: [128])
            let burst = try XCTUnwrap(releases(mix, voice: voice, rate: rate).first)
            let release = burst.map { Double(mix[$0] - voice[$0]) }
            // RMS slope relative to RMS level measures brightness independently of
            // loudness. A volume swell alone would leave this ratio unchanged.
            func noiseProfile(_ samples: ArraySlice<Double>) -> (level: Double, brightness: Double) {
                let energy = samples.reduce(0.0) { $0 + $1 * $1 }
                let slopeEnergy = zip(samples.dropFirst(), samples).reduce(0.0) {
                    let delta = $1.0 - $1.1
                    return $0 + delta * delta
                }
                return (sqrt(energy / Double(samples.count)), sqrt(slopeEnergy / energy))
            }
            let opening = noiseProfile(release[(release.count / 12)..<(release.count / 4)])
            let body = noiseProfile(release[(release.count * 5 / 12)..<(release.count * 2 / 3)])
            XCTAssertGreaterThan(body.level, 1.4 * opening.level)
            XCTAssertGreaterThan(body.brightness, 1.2 * opening.brightness)
            let width = rate / 100
            XCTAssertGreaterThanOrEqual(release.count, width)
            guard release.count >= width else { continue }
            // Measuring 10 ms at a time also catches a sliding beep whose pitch
            // would spread across many frequencies in a spectrum of the whole release.
            let starts = stride(from: 0, through: release.count - width, by: width / 2)
            let windows = starts.map { Array(release[$0..<($0 + width)]) }
            let energies = windows.map { $0.reduce(0.0) { $0 + $1 * $1 } }
            let loudest = try XCTUnwrap(energies.max())
            XCTAssertGreaterThan(loudest, 0)
            for (samples, energy) in zip(windows, energies) where energy >= loudest * 0.05 {
                var peakFraction = 0.0
                for frequency in stride(from: 500.0, through: 3_000.0, by: 50.0) {
                    let amplitude = toneAmplitude(samples, rate: rate, frequency: frequency)
                    peakFraction = max(peakFraction, amplitude * amplitude * Double(width) / (2 * energy))
                }
                XCTAssertLessThan(peakFraction, 0.55, "Single pitch dominates release at \(rate) Hz")
            }
        }
    }

    private func toneAmplitude(_ samples: [Double], rate: Int, frequency: Double) -> Double {
        let radians = 2 * Double.pi * frequency / Double(rate)
        var real = 0.0
        var imaginary = 0.0
        for (index, sample) in samples.enumerated() {
            real += sample * cos(radians * Double(index))
            imaginary += sample * sin(radians * Double(index))
        }
        return 2 * hypot(real, imaginary) / Double(samples.count)
    }

    func testRadioColorationAtSoftAndConversationalLevels() throws {
        let rate = 48_000
        let frequencies = [270.0, 830.0, 1_410.0, 2_410.0]
        for peak in [0.05, 0.15] {
            // Simultaneous tones keep speech bands under the same compressor gain.
            let input = (0..<(rate / 4)).map { index in
                let time = Double(index) / Double(rate)
                return Float(peak / Double(frequencies.count) * frequencies.reduce(0.0) { $0 + cos(2 * .pi * $1 * time) })
            }
            let mix = try render(input, rate: rate, click: false, blocks: unevenBlocks)
            let steady = mix.suffix(rate / 10).map(Double.init)
            let bass = toneAmplitude(steady, rate: rate, frequency: frequencies[0])
            let mids = toneAmplitude(steady, rate: rate, frequency: frequencies[1])
            let presence = toneAmplitude(steady, rate: rate, frequency: frequencies[2])
            let upperMids = toneAmplitude(steady, rate: rate, frequency: frequencies[3])
            XCTAssertGreaterThan(mids, 0.001)
            XCTAssertLessThan(bass, mids * 0.4)
            XCTAssertGreaterThan(presence, mids * 1.15)
            // Small-speaker resonance colors the mids while retaining upper speech detail.
            XCTAssertGreaterThan(presence, upperMids * 3)
            XCTAssertGreaterThan(upperMids, mids * 0.15)

            let note = tone(0.25, rate: rate, frequency: 600, level: peak)
            let driven = try render(note, rate: rate, click: false, blocks: unevenBlocks)
            let tail = driven.suffix(rate / 10).map(Double.init)
            let fundamental = toneAmplitude(tail, rate: rate, frequency: 600)
            let thirdHarmonic = toneAmplitude(tail, rate: rate, frequency: 1_800)
            XCTAssertGreaterThan(thirdHarmonic, fundamental * 0.02)

            // Six 600 Hz periods cancel the voice and all of its harmonics.
            // The residual should contain quiet carrier texture under the note.
            let delay = rate / 100
            let differenceEnergy = zip(tail.dropFirst(delay), tail).reduce(0.0) {
                let difference = $1.0 - $1.1
                return $0 + difference * difference
            }
            let energy = tail.dropFirst(delay).reduce(0.0) { $0 + $1 * $1 }
            let residual = sqrt(differenceEnergy / (2 * energy))
            XCTAssertGreaterThan(residual, 0.02)
            XCTAssertLessThan(residual, 0.15)
        }
    }

    func testStartupSilenceAndShortImpulseNeverArmClick() throws {
        let rate = 44_100
        let idle = quiet(2.0, rate: rate)
        XCTAssertEqual(try render(idle, rate: rate, blocks: unevenBlocks), idle)
        let input = [Float(0.9)] + idle
        XCTAssertEqual(try render(input, rate: rate, blocks: [128]),
                       try render(input, rate: rate, click: false, blocks: unevenBlocks))
    }

    func testDisabledClickPreservesImmediateFilteredVoiceAndHeadroom() throws {
        let rate = 48_000
        let speech = tone(0.2, rate: rate, level: 0.8)
        let input = speech + quiet(1.1, rate: rate)
        let mix = try render(input, rate: rate, blocks: [63])
        let voice = try render(input, rate: rate, click: false, blocks: unevenBlocks)
        XCTAssertEqual(mix.prefix(speech.count), voice.prefix(speech.count))
        XCTAssertGreaterThan(abs(voice[0]), 0.001)
        XCTAssertNotEqual(voice[0], speech[0])
        XCTAssertLessThan(try XCTUnwrap(voice.map(abs).max()), 0.81)
        XCTAssertTrue(voice.suffix(rate / 2).allSatisfy { $0 == 0 })
        func bandRMS(_ hz: Double) throws -> Double {
            let audio = try render(tone(0.1, rate: rate, frequency: hz), rate: rate, click: false, blocks: [256])
            let tail = audio.suffix(rate / 20)
            return sqrt(tail.reduce(0.0) { $0 + Double($1) * Double($1) } / Double(tail.count))
        }
        let mid = try bandRMS(800)
        XCTAssertLessThan(try bandRMS(80), mid * 0.1)
        XCTAssertLessThan(try bandRMS(8_000), mid * 0.2)
    }

    func testSensitivityHysteresisAndAdjustedSilence() throws {
        let rate = 48_000
        // -45.5 dBFS RMS, between -42 dBFS start and -48 dBFS release.
        let soft = tone(0.5, rate: rate, level: 0.0075)
        let silence = quiet(0.8, rate: rate)
        let onlySoft = soft + silence
        let voice = try render(onlySoft, rate: rate, click: false, blocks: [511])
        XCTAssertEqual(try render(onlySoft, rate: rate, blocks: unevenBlocks), voice)
        let sensitive = try render(onlySoft, rate: rate, threshold: -50, blocks: unevenBlocks)
        XCTAssertEqual(releases(sensitive, voice: voice, rate: rate).count, 1)

        let phrase = tone(0.1, rate: rate) + soft
        let input = phrase + silence
        let mix = try render(input, rate: rate, silence: 0.12, blocks: unevenBlocks)
        let reference = try render(input, rate: rate, click: false, blocks: [512])
        let bursts = releases(mix, voice: reference, rate: rate)
        XCTAssertEqual(bursts.count, 1)
        let first = try XCTUnwrap(bursts.first)
        XCTAssertEqual(Double(first.lowerBound - phrase.count) / Double(rate), 0.1225, accuracy: 0.003)
    }

    func testResetDiscardsPendingAndPlayingClick() throws {
        for rate in [8_000, 48_000, 768_000] {
            let dsp = try XCTUnwrap(RadioDSPCreate(Double(rate)))
            defer { RadioDSPDestroy(dsp) }
            for pause in [0.1, 0.48] {
                let beforeReset = tone(0.12, rate: rate, level: 1) + quiet(pause, rate: rate)
                let output = beforeReset.map { RadioDSPProcessSample(dsp, $0) }
                XCTAssertTrue(output.allSatisfy { $0.isFinite && abs($0) < 0.9 })
                RadioDSPReset(dsp)
                let afterReset = quiet(0.7, rate: rate).map { RadioDSPProcessSample(dsp, $0) }
                XCTAssertTrue(afterReset.allSatisfy { $0 == 0 })
            }
        }
    }
}
