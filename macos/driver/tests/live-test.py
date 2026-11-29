#!/usr/bin/env python3

from array import array
from contextlib import ExitStack
from math import sqrt
from pathlib import Path
from select import select
from subprocess import PIPE, Popen, run
from sys import byteorder
from tempfile import TemporaryDirectory
from time import monotonic, sleep
import wave

RATE = 48_000
CHANNELS = 2


def start(stack, probe, *arguments):
    process = Popen([probe, *arguments], stdout=PIPE, text=True)
    try:
        if not select([process.stdout], [], [], 8)[0] or not process.stdout.readline().strip():
            raise RuntimeError(f"Probe failed to start {arguments[0]}")
    except BaseException:
        process.kill()
        process.wait()
        process.stdout.close()
        raise

    def close():
        if process.poll() is None:
            process.kill()
        process.wait()
        process.stdout.close()

    stack.callback(close)
    return process, monotonic()


def load(path):
    with wave.open(str(path)) as capture:
        assert (capture.getframerate(), capture.getnchannels(), capture.getsampwidth()) == (RATE, CHANNELS, 2)
        pcm = array("h", capture.readframes(capture.getnframes()))
    if byteorder != "little":
        pcm.byteswap()
    return pcm


def frame_index(record_start, instant):
    return round((instant - record_start) * RATE) * CHANNELS


def window(pcm, record_start, start_time, end_time):
    start = frame_index(record_start, start_time)
    end = frame_index(record_start, end_time)
    assert 0 <= start < end <= len(pcm), "Recording did not cover test window"
    return pcm[start:end]


def check_silence(captures, intervals):
    for pcm, started in captures:
        for name, begin, end in intervals:
            assert not any(window(pcm, started, begin, end)), f"Expected silence {name}"


def tone_window(pcm, record_start, tone_start):
    start = frame_index(record_start, tone_start - 0.2)
    search_end = frame_index(record_start, tone_start + 0.5)
    assert 0 <= start < search_end < len(pcm), "Recording missed tone onset"
    onset = next((index for index in range(start, search_end, CHANNELS)
                  if abs(pcm[index]) > 1000 or abs(pcm[index + 1]) > 1000), None)
    assert onset is not None, "Tone onset never reached recording"
    begin = onset + round(0.35 * RATE) * CHANNELS
    samples = pcm[begin:begin + RATE * CHANNELS // 2]
    assert len(samples) == RATE * CHANNELS // 2, "Recording ended during tone"
    for channel, expected_rms, frequency in [(0, 0.212, 440), (1, 0.141, 670)]:
        signal = samples[channel::CHANNELS]
        rms = sqrt(sum(value * value for value in signal) / len(signal)) / 32767
        assert abs(rms - expected_rms) < 0.015, f"Unexpected channel {channel} RMS {rms:.3f}"
        rising_edges = sum(previous <= 0 < value for previous, value in zip(signal, signal[1:]))
        assert abs(rising_edges * 2 - frequency) < 15, f"Unexpected channel {channel} frequency"
    return samples


def verify(probe, directory):
    run([probe, "discover"], check=True)
    paths = [directory / "first.wav", directory / "second.wav"]
    with ExitStack() as stack:
        recorders = [start(stack, probe, "record", path, "9") for path in paths]
        sleep(0.6)
        graceful, first_start = start(stack, probe, "tone", "2")
        assert graceful.wait(timeout=5) == 0, "Tone did not stop normally"
        graceful_stop = monotonic()
        sleep(1.0)
        interrupted, second_start = start(stack, probe, "tone", "10")
        sleep(2.0)
        interrupted.kill()
        assert interrupted.wait(timeout=5) < 0, "Tone did not terminate by signal"
        interrupted_stop = monotonic()
        for recorder, _ in recorders:
            assert recorder.wait(timeout=12) == 0, "Recorder did not finish"

    captures = [(load(path), record[1]) for path, record in zip(paths, recorders)]
    check_silence(captures, [
        ("before start", first_start - 0.4, first_start - 0.15),
        ("after stop", graceful_stop + 0.25, second_start - 0.2),
        ("after producer exit", interrupted_stop + 0.4, interrupted_stop + 0.9)
    ])
    for started in [first_start, second_start]:
        first, second = [tone_window(pcm, record_start, started)
                         for pcm, record_start in captures]
        identical = sum(a == b for a, b in zip(first, second)) / len(first)
        assert identical > 0.98, f"Recorders only matched {identical:.1%} of stereo samples"


if __name__ == "__main__":
    with TemporaryDirectory() as temporary:
        directory = Path(temporary)
        binary = directory / "live-probe"
        run([Path(__file__).with_name("live.sh"), "--build", binary], check=True)
        verify(binary, directory)
    print("Two RadioMic recorders received matching stereo tone and silence across stop, restart and producer exit")
