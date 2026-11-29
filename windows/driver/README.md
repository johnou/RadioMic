# RadioMic Microphone driver

RadioMic exposes a WaveRT capture endpoint on Windows 11 x64. The tray app feeds it 48 kHz mono PCM16. Use the microphone in Windows Sound settings or an application that records audio.

## Build

Install Visual Studio 2022 with Desktop development with C++, matching Windows SDK and WDK 10.0.26100, and Git. From an x64 Developer PowerShell, run:

```powershell
.\windows\driver\Build-Driver.ps1
```

The script verifies and patches the archived SysVAD source, builds `RadioMicMic.sys`, checks the INF, and generates the catalog. The package lands in `windows\driver\dist` by default. Use `-OutputDirectory` to choose a destination, `-SourceArchive` to reuse the verified Microsoft archive, or `-StageOnly -StageDirectory <new-path>` to inspect the patched source without building it.

For local device tests, use a disposable Windows test machine prepared to trust your test certificate. Test-sign the SYS before regenerating and signing the catalog. Install the signed package through the RadioMic installer or use Microsoft's DevCon from an elevated developer shell to create the root devnode:

```powershell
devcon.exe install .\windows\driver\dist\RadioMicMic.inf 'ROOT\RADIOMICMIC'
```

For distribution, submit the driver package to the Microsoft Hardware Dev Center for release signing. Package the signed INF, SYS, CAT and MS-PL notice with the Windows installer. [Driver signing options](https://learn.microsoft.com/windows-hardware/drivers/dashboard/driver-signing-offerings)

## Producer protocol

Open `\\.\RadioMicProducer` with `GENERIC_WRITE`, no sharing, and synchronous I/O. One process in the active local console session can open it at a time. Send 1–4,800 signed PCM16 samples per `WriteFile` with byte count equal to twice the sample count. Use small writes paced by the physical input clock.

| Request | Input | Output |
| --- | --- | --- |
| `0x22A000` clear | Empty | Empty |
| `0x22A004` status | Empty | 12 bytes with signed queued frames, unsigned target frames and unsigned running WaveRT stream count in that order |

All fields and samples are little-endian. Clear flushes pending bytes. The driver emits silence when PCM is missing or the writer closes. Session disconnect, logoff, and device stop revoke the writer and clear existing WaveRT buffers. A new writer starts with an empty queue. Unread audio is discarded on overrun. With no running capture streams, incoming audio is discarded.

## Verify

Run the portable test on any host with a C++17 compiler. It covers independent readers, wraparound, clear, overflow, underrun, and reopening without stale audio.

```sh
c++ -std=c++17 -Wall -Wextra -Werror windows/driver/RadioMicHistory.cpp \
  windows/driver/tests/history.cpp -o /tmp/radiomic-history-test
/tmp/radiomic-history-test
```

With the test-signed driver running on Windows 11 x64, compile and run the live test:

```powershell
cl.exe /nologo /std:c++17 /EHsc windows\driver\tests\endpoint.cpp winmm.lib /Feendpoint.exe
.\windows\driver\tests\Test-Endpoint.ps1 -Tester .\endpoint.exe
```

The live test opens two independent recorders, feeds a known signal, verifies rejection of invalid writes and a second producer, terminates the first writer, then checks both recorders receive silence. For a speech sample, start two `endpoint record output.pcm 20` commands with different output paths, then run `endpoint produce speech.pcm` with 48 kHz mono PCM16 raw input. For session switching, run the producer with `loop`, switch Windows users, record silence in the new session, and start a new producer there. The former producer's handle should fail when it attempts another write. Verify in Sound settings that RadioMic appears once under Input and that no RadioMic playback endpoint appears.

## Upstream source

Build stages Microsoft's Windows Driver Samples at commit `d49bb7d72f3651952b2b6e4ad28d14fe2247eb69`. The SysVAD changes use the Microsoft Public License. [Pinned SysVAD source](https://github.com/microsoft/Windows-driver-samples/tree/d49bb7d72f3651952b2b6e4ad28d14fe2247eb69/audio/sysvad) · [Microsoft Public License](LICENSE.MS-PL)
