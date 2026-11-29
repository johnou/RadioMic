# RadioMic virtual microphone plan

The Windows sections below document the 1.1.0 driver prototype. Windows 1.2.0 routes audio through VB-CABLE. See the [current Windows setup](../README.md#windows-11-x64).

Ship one installer per platform. A user installs RadioMic, presses **Start**, and selects **RadioMic Microphone** in a call app or system input settings. The caller hears the handheld-radio voice and end-of-talk squelch. Ordinary playback goes to the user's chosen speakers or headphones. Neither platform requires a separate virtual cable installation.

**First milestone:** On the M4, install a prototype virtual microphone and record a known phrase through it with BlackHole absent. Build the Windows version after this path works. Start Windows signing enrollment in parallel.

## Three components, one repository

| Component | Proposed implementation | Owns |
| --- | --- | --- |
| Shared audio core | Keep the C engine from RadioMic 1.0.2, commit `701d4de`. Link it into both apps. | Voice processing, phrase detection, release sound, settings values, and reset behavior. |
| macOS package | Existing Swift menu-bar app plus a C Core Audio `AudioServerPlugIn` running in user space. | Physical mic capture, permission, routing, and the virtual microphone. |
| Windows package | Rust tray app using WASAPI plus a small WDK WaveRT capture driver in C or C++. Initial target is Windows 11 x64. | Mic selection, capture, clock correction, and the virtual microphone. Only the driver runs in kernel mode. |

The apps own capture and run the effect. The virtual devices deliver finished samples to recorders and call apps. Swift stays in the Mac app. The existing C interface gives Rust a small integration point. A future Rust implementation of the core can use the same audio fixtures to prove it preserves the sound. [Shared DSP interface](../Sources/RadioDSP/include/RadioDSP.h)

## Delivery sequence

### 1. Freeze the sound and define the handoff

Generate reference output from 1.0.2 for quiet speech, loud speech, a 200 ms mid-phrase pause, two separate phrases, and silence. Add a portable runner and a block-processing entry point over the existing sample loop. Process at the negotiated rate and convert to the device format at the platform boundary. Exercise different block sizes. Compare sample timing exactly and amplitudes within a documented floating-point tolerance.

Use a bounded, preallocated audio buffer at the device boundary. Each start or reconnect begins a fresh stream. On Stop, producer loss, or missing frames, readers get silence and the device discards stale samples. A second recorder must be able to read the same live audio. Keep allocation, blocking calls, and logging off the audio callbacks.

### 2. Prove the Mac device before replacing BlackHole

Build a HAL plug-in with two stable device UIDs: a public input named **RadioMic Microphone** and a hidden stereo output for the app to feed. Give both sides a common clock and a timestamped buffer. Adapt the existing private aggregate to pair the physical mic with the hidden output. Keep the physical mic as clock source and enable drift correction on the feeder. The app continues to own microphone permission. [Existing route](../Sources/RadioMic/HALRoute.swift) · [Apple virtual device sample](https://developer.apple.com/documentation/coreaudio/creating-an-audio-server-driver-plug-in)

**Pass on M4:** Resolve the hidden output by UID, verify it becomes an active aggregate member, and send a known signal. Two independent recorders should receive the same signal from the public input. Keep a recorder open while stopping, restarting, and quitting the producer. Verify silence while stopped and fresh audio on restart. If the hidden output cannot join the aggregate reliably, prototype a private app-to-plug-in connection before proceeding. [Apple plug-in communication guidance](https://developer.apple.com/library/archive/qa/qa1811/_index.html)

### 3. Deliver the Mac upgrade

Package the app and HAL plug-in in one administrator-authorized installer. Preserve the app bundle ID and existing click, sensitivity, and silence settings. Give the new device its own UID. Prompt existing users to select **RadioMic Microphone** once, and leave their BlackHole installation and sound defaults under their control. Provide an uninstaller for RadioMic-owned components and a rollback procedure for 1.0.2.

**Pass on a clean Mac and an upgraded Mac:** Install, allow mic access, record in QuickTime, upgrade, and uninstall. Verify device discovery after reboot, one public RadioMic input, ordinary playback isolation, and no duplicate devices. For public distribution, sign the app and plug-in with Developer ID Application, sign the package with Developer ID Installer, then notarize and staple it. [Apple packaging guide](https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution)

### 4. Prove the Windows device independently of the tray UI

Start from Microsoft's SysVAD sample. Expose one public capture endpoint named **RadioMic Microphone**. Replace the sample tone with audio from a restricted, single-writer app connection. Start with fixed 48 kHz mono PCM for that connection. Validate packet sizes and pace capture using the device clock. Close the writer and flush buffered speech when the producer exits or its user session ends. [Microsoft SysVAD sample](https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad)

**Pass on a Windows 11 x64 test machine:** Send the reference phrase from a small test producer. Capture it in two independent recorders with VB-CABLE absent. Reject a second writer. Kill the producer and confirm both recorders get silence. Reopen the endpoint under a new user session and confirm that audio from the previous session is gone.

### 5. Connect the Windows app and qualify both releases

Let the user pick a physical mic and save its WASAPI endpoint ID. Exclude RadioMic's own input from capture choices. Run the shared DSP in the tray app. Adapt the sample rate to keep the output buffer near its target as the physical and virtual clocks drift. Revalidate on device loss, wake, or replacement. Restore the same Start/Stop, route status, and tuning controls as macOS. [Microsoft endpoint IDs](https://learn.microsoft.com/en-us/windows/win32/coreaudio/endpoint-id-strings)

| Release check | Acceptance |
| --- | --- |
| Sound and isolation | Record a quiet first syllable, a brief pause, and a phrase ending. Hear the full voice and one full squelch. With headphones connected, system playback stays out of the recording. |
| Recovery | Stop mid-phrase, unplug the mic, and sleep/wake. The receiver gets silence during loss. Fresh speech resumes without an orphan click or feedback after choosing RadioMic as the default input. |
| Long call | Run 30 minutes on each target. Require zero steady-state buffer underruns or overruns and no accumulating delay between capture and virtual-mic recording. Compare timed markers at the beginning and end. Record whether a remote listener hears the full click with normal and reduced noise suppression. |
| Windows distribution | Test install, upgrade, rollback, and removal with Secure Boot and Memory Integrity enabled on a physical x64 PC. Budget for Hardware Dev Center enrollment, signing credentials, HLK testing, and Microsoft release signing. [Microsoft signing options](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/driver-signing-offerings) |

Release macOS once its gates pass. Release Windows once its hardware and signing gates pass. Keep the 1.0.2 fixtures as the common sound reference for both.


## Local implementation results

| Check | Result |
| --- | --- |
| Shared sound | All five 1.0.2 fixtures passed on Apple silicon and with an x64 Windows executable under Wine. Inputs cover quiet and loud voiced signals, a 200 ms pause, separated phrases, and sustained silence. |
| Packaged Mac audio path | Two clients of the extracted, signed HAL bundle each received 582,000 sample frames from the production callback. Both matched the 1.0.2 PCM16 reference exactly and returned silence across producer stop and restart. This used an in-process driver host. |
| Mac installer | Built arm64 app and HAL bundle, verified their ad hoc signatures after package extraction, and confirmed macOS Installer selected the payload on the startup volume. System installation, Core Audio discovery, a real call, and uninstall still need a live run. |
| Windows app and driver | Linked x64 GUI executable, PnP setup helper, endpoint test utility, and native WaveRT driver. The cross-build used the 26100 SDK and WDK, with an equivalent explicit enum base in a scratch KMDF header for Clang. The Windows 26100 INF validator accepted the shipped INF and rejected a malformed control under Wine. |
| Windows timing | Four simulated 30-minute runs at 44.1 and 48 kHz with ±500 ppm clock skew and two readers produced zero steady-state underruns or overflows. The largest first-to-last marker delay change was 4.77 ms. Hardware scheduling and real calls remain open. |
| Windows packaging | Inno Setup compiled the installer script using an intentionally invalid catalog as a packaging fixture. Production packaging checks the catalog against both the INF and SYS. Distribution still needs a Microsoft-signed driver and a native x64 install, upgrade and uninstall run. |

For live Windows checks, the [driver test instructions](https://github.com/johnou/RadioMic/blob/f79f3da/windows/driver/README.md) cover simultaneous recording, producer death, writer exclusion, and session changes. For the Mac package and the aggregate-route probe, see [setup and verification](../README.md).
