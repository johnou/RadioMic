#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>

#include "../RadioMicProtocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

static_assert(sizeof(RadioMicProducerStatus) == 12);
constexpr auto framesPerPacket = RADIOMIC_SAMPLE_RATE / 100;

[[noreturn]] void WindowsError(const char* operation)
{
    throw std::runtime_error(std::string(operation) + " failed with " + std::to_string(GetLastError()));
}

void CheckWave(MMRESULT status, const char* operation)
{
    if (status != MMSYSERR_NOERROR) {
        throw std::runtime_error(std::string(operation) + " failed with " + std::to_string(status));
    }
}

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle()
    {
        if (value && value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

HANDLE OpenProducer()
{
    return CreateFileW(RADIOMIC_PRODUCER_PATH, GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void Clear(HANDLE driver)
{
    DWORD bytes = 0;
    if (!DeviceIoControl(driver, RADIOMIC_IOCTL_CLEAR, nullptr, 0, nullptr, 0, &bytes, nullptr)) {
        WindowsError("clear");
    }
}

RadioMicProducerStatus Status(HANDLE driver)
{
    RadioMicProducerStatus status{};
    DWORD bytes = 0;
    if (!DeviceIoControl(driver, RADIOMIC_IOCTL_STATUS, nullptr, 0,
            &status, sizeof(status), &bytes, nullptr)) {
        WindowsError("status");
    }
    if (bytes != sizeof(status) || status.target_frames != RADIOMIC_QUEUE_TARGET_FRAMES) {
        throw std::runtime_error("Producer status ABI differs");
    }
    return status;
}

void VerifyProtocol(HANDLE driver)
{
    Handle second(OpenProducer());
    if (second.value != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) {
        throw std::runtime_error("Second writer was not rejected with ERROR_SHARING_VIOLATION");
    }

    std::array<char, (RADIOMIC_MAX_WRITE_FRAMES + 1) * sizeof(int16_t)> invalid{};
    for (const DWORD length : {DWORD{1}, static_cast<DWORD>(invalid.size())}) {
        DWORD bytes = 0;
        if (WriteFile(driver, invalid.data(), length, &bytes, nullptr) ||
            GetLastError() != ERROR_INVALID_PARAMETER) {
            throw std::runtime_error("Driver accepted an invalid PCM write length");
        }
    }

    Clear(driver);
    if (Status(driver).queued_frames != 0) {
        throw std::runtime_error("Driver retained queued audio after clear");
    }
}

void Produce(const wchar_t* path, bool loop)
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    std::ifstream pcm(std::filesystem::path(path), std::ios::binary | std::ios::ate);
    if (!pcm || pcm.tellg() <= 0 || pcm.tellg() % sizeof(int16_t) != 0) {
        throw std::runtime_error("Expected nonempty signed PCM16 mono raw data");
    }
    pcm.seekg(0);

    Handle driver(OpenProducer());
    if (driver.value == INVALID_HANDLE_VALUE) {
        WindowsError("open producer");
    }
    VerifyProtocol(driver.value);

    const auto deadline = Clock::now() + 10s;
    while (Status(driver.value).active_capture_streams == 0) {
        if (Clock::now() >= deadline) {
            throw std::runtime_error("Start at least one recorder before producing");
        }
        std::this_thread::sleep_for(20ms);
    }

    std::array<int16_t, framesPerPacket> packet{};
    for (unsigned queued = 0; queued < RADIOMIC_QUEUE_TARGET_FRAMES; queued += framesPerPacket) {
        DWORD written = 0;
        if (!WriteFile(driver.value, packet.data(), sizeof(packet), &written, nullptr)) {
            WindowsError("prime producer");
        }
        if (written != sizeof(packet)) {
            throw std::runtime_error("Driver returned short write while priming");
        }
    }
    auto due = Clock::now();
    do {
        while (pcm.read(reinterpret_cast<char*>(packet.data()), sizeof(packet)) || pcm.gcount() > 0) {
            const auto count = static_cast<DWORD>(pcm.gcount());
            DWORD written = 0;
            std::this_thread::sleep_until(due);
            if (!WriteFile(driver.value, packet.data(), count, &written, nullptr)) {
                WindowsError("write audio");
            }
            if (written != count) {
                throw std::runtime_error("Driver returned short write");
            }
            due += 10ms;
        }
        if (!pcm.eof()) {
            throw std::runtime_error("Could not read input file");
        }
        pcm.clear();
        pcm.seekg(0);
    } while (loop);

    std::this_thread::sleep_until(due + 100ms);
    Clear(driver.value);
}

UINT FindDevice()
{
    constexpr wchar_t name[] = L"RadioMic Microphone";
    const auto count = waveInGetNumDevs();
    UINT chosen = WAVE_MAPPER;
    for (UINT id = 0; id < count; ++id) {
        WAVEINCAPSW caps{};
        if (waveInGetDevCapsW(id, &caps, sizeof(caps)) == MMSYSERR_NOERROR &&
            std::wcsncmp(caps.szPname, name, std::size(name) - 1) == 0) {
            if (chosen != WAVE_MAPPER) {
                throw std::runtime_error("Multiple RadioMic waveIn endpoints found");
            }
            chosen = id;
        }
    }

    if (chosen == WAVE_MAPPER) {
        throw std::runtime_error("RadioMic Microphone waveIn endpoint missing");
    }
    return chosen;
}

void Record(const wchar_t* path, unsigned seconds)
{
    constexpr auto captureFrames = framesPerPacket * 2;
    std::array<std::array<int16_t, captureFrames>, 4> audio{};
    std::array<WAVEHDR, audio.size()> buffers{};
    std::ofstream pcm(std::filesystem::path(path), std::ios::binary);
    if (!pcm || seconds == 0 || seconds > 3600) {
        throw std::runtime_error("Expected output path and duration in seconds between 1 and 3600");
    }

    Handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!event.value) {
        WindowsError("create event");
    }
    const WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, RADIOMIC_SAMPLE_RATE,
        RADIOMIC_SAMPLE_RATE * sizeof(int16_t), sizeof(int16_t), 16, 0};
    HWAVEIN stream = nullptr;
    CheckWave(waveInOpen(&stream, FindDevice(), &format,
        reinterpret_cast<DWORD_PTR>(event.value), 0, CALLBACK_EVENT | WAVE_FORMAT_DIRECT), "open capture");
    struct WaveIn {
        HWAVEIN stream;
        decltype(buffers)& headers;
        ~WaveIn()
        {
            waveInReset(stream);
            for (auto& header : headers) {
                if (header.dwFlags & WHDR_PREPARED) {
                    waveInUnprepareHeader(stream, &header, sizeof(header));
                }
            }
            waveInClose(stream);
        }
    } cleanup{stream, buffers};

    for (size_t i = 0; i < buffers.size(); ++i) {
        auto& header = buffers[i];
        header.lpData = reinterpret_cast<char*>(audio[i].data());
        header.dwBufferLength = sizeof(audio[i]);
        CheckWave(waveInPrepareHeader(stream, &header, sizeof(header)), "prepare buffer");
        CheckWave(waveInAddBuffer(stream, &header, sizeof(header)), "add buffer");
    }
    CheckWave(waveInStart(stream), "start capture");

    DWORD remaining = static_cast<DWORD>(seconds * RADIOMIC_SAMPLE_RATE * sizeof(int16_t));
    size_t read = 0;
    while (remaining) {
        auto& header = buffers[read];
        if (!(header.dwFlags & WHDR_DONE)) {
            if (WaitForSingleObject(event.value, 3000) != WAIT_OBJECT_0) {
                throw std::runtime_error("Capture buffer timeout");
            }
            continue;
        }

        const auto bytes = std::min(remaining, header.dwBytesRecorded);
        pcm.write(header.lpData, bytes);
        if (!pcm) {
            throw std::runtime_error("Could not write capture");
        }
        remaining -= bytes;
        CheckWave(waveInAddBuffer(stream, &header, sizeof(header)), "return buffer");
        read = (read + 1) % buffers.size();
    }
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if ((argc == 3 || argc == 4) && std::wcscmp(argv[1], L"produce") == 0) {
            const bool loop = argc == 4 && std::wcscmp(argv[3], L"loop") == 0;
            if (argc == 3 || loop) {
                Produce(argv[2], loop);
                return 0;
            }
        } else if (argc == 4 && std::wcscmp(argv[1], L"record") == 0) {
            wchar_t* end = nullptr;
            const auto seconds = std::wcstoul(argv[3], &end, 10);
            if (end != argv[3] && *end == L'\0') {
                Record(argv[2], seconds);
                return 0;
            }
        }
        std::fputs("Usage: endpoint produce input.pcm [loop] OR endpoint record output.pcm seconds\n", stderr);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
    }
    return 1;
}
