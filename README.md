# RadioMic

RadioMic turns speech into an old handheld-radio transmission. Callers hear the voice and a short squelch when you stop talking. Both apps use the same C processor and publish **RadioMic Microphone** as a recording input.

## macOS

On an Apple silicon MacBook with macOS 14 or newer, open `dist/native/RadioMic.pkg`, approve installation, and restart when convenient to load the driver. Open **Applications → RadioMic**, press **Start**, and allow microphone access. Select **RadioMic Microphone** in your call app. Leave your headphones or speakers selected for playback.

Upgrading from 1.0.2? Quit the old menu-bar app before opening the installed copy. Switch the call input from **BlackHole 2ch** to **RadioMic Microphone** once. RadioMic reuses the existing click, sensitivity and silence preferences. BlackHole can coexist with the new device.

Build locally from the repository root with Xcode and its command-line tools.

```sh
make test
make package
open dist/native/RadioMic.pkg
```

Local builds use ad hoc signatures on the app and HAL bundle. The local installer is unsigned. A distribution build needs Developer ID identities and a saved notarytool profile. The release target signs both binaries, signs the installer, waits for notarization and staples the accepted ticket. [Apple distribution guide](https://developer.apple.com/documentation/xcode/packaging-mac-software-for-distribution)

```sh
make release-package \
  SIGN_IDENTITY="Developer ID Application: Your Name (TEAMID)" \
  INSTALLER_IDENTITY="Developer ID Installer: Your Name (TEAMID)" \
  NOTARY_PROFILE="radiomic"
```

**Recovery.** For blocked microphone access, enable RadioMic under **System Settings → Privacy & Security → Microphone**. For a missing device, install the full package, restart, then press **Retry**. Open the laptop lid if the built-in mic is unavailable. A stopped app sends silence. To speak normally again, choose the physical mic in your call app.

**Removal and rollback.** Quit RadioMic, select another input, then run the command below. Restart to unload the HAL bundle. To return to 1.0.2, reopen your saved 1.0.2 app with BlackHole 2ch selected. If you need to rebuild it, `git worktree add --detach ../RadioMic-1.0.2 701d4de` creates a separate source tree. Run `make -C ../RadioMic-1.0.2 app` there.

```sh
sudo /Applications/RadioMic.app/Contents/Resources/uninstall
```

## Windows 11 x64

Windows builds are experimental. Source and packaging tools are available locally. A public installer requires Microsoft driver signing and hardware qualification.

Install the RadioMic package, open **RadioMic** from Start, pick your microphone in the tray menu, and start processing. Choose **RadioMic Microphone** in the call app. If Windows blocks capture, enable microphone access for desktop apps under **Settings → Privacy & security → Microphone**. The installer registers one WaveRT capture endpoint. RadioMic needs no virtual cable utility.

Build in an x64 Visual Studio Developer PowerShell with the Windows SDK and WDK 10.0.26100.0, Git, Rust's `x86_64-pc-windows-msvc` target and Inno Setup 6.3 or later.

```powershell
.\windows\driver\Build-Driver.ps1
cargo test --locked --manifest-path windows/app/Cargo.toml
cmake -S Tests/PortableDSP -B dist/parity
cmake --build dist/parity --config Release
ctest --test-dir dist/parity -C Release --output-on-failure
```

For a development installer, supply the **test-signed driver package** from your configured test machine. The test build targets an isolated Windows driver test environment. For distribution, supply a **Microsoft-signed driver package** and an Authenticode certificate for the app and installer. The packaging script checks the catalog against the driver and INF. [Microsoft driver signing](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/driver-signing-offerings)

```powershell
.\windows\package\build.ps1 -TestPackage -DriverDir C:\RadioMic\test-signed
.\windows\package\build.ps1 -DriverDir C:\RadioMic\release-signed `
    -CertificateSHA1 $env:RADIOMIC_CERT -TimestampUrl $env:RADIOMIC_TIMESTAMP_URL
```

Installers appear under `dist/windows`. Quit the tray app before upgrading. To remove it, choose **Settings → Apps → Installed apps → RadioMic → Uninstall**. To roll back, uninstall the current version and run the previously signed installer.

## Adjust the sound

- **End-of-talk click** adds a 60 ms squelch. A low thump builds into a burst of static, then cuts off with a speaker tick. Turning it off preserves the radio voice.
- **Detection sensitivity** sets the speech threshold. Move right for a quieter voice. Move left if background noise keeps triggering clicks. The initial threshold is −42 dBFS RMS.
- **Silence interval** sets the pause that ends a phrase. The default is 450 ms. Increase it if you hear clicks between words.

The voice effect cuts bass and emphasizes consonants. Two short reflections model the hollow sound of a handheld speaker. A little static follows the voice level and falls silent between syllables. Louder peaks soften as the modeled speaker cone reaches its limit.

The voice stays live between phrases. The detector measures the physical mic before processing. Speech must cross the start threshold for 35 ms to arm a click. A lower release threshold keeps soft syllables in the same phrase. RadioMic synthesizes the release before streaming. Its rise and cutoff follow measurements from LukaCafuka’s recording of an ELBEX GT 410 handheld. [Reference recording](https://freesound.org/people/LukaCafuka/sounds/760245/) · [Release synthesizer](Sources/RadioDSP/RadioDSP.c)

## Audio path

| Component | Responsibility |
| --- | --- |
| Shared C DSP | Downstream of microphone capture. Shapes the voice, detects phrase endings, and synthesizes the squelch. |
| Mac menu-bar app and HAL plug-in | Swift selects the built-in mic and clocks a private aggregate. Stereo output goes to the driver's hidden feeder with drift correction. The public input reads timestamped 48 kHz frames. Both channels carry the processed mono signal. The driver runs in user space. |
| Windows tray app and WaveRT driver | Rust captures with WASAPI, downmixes, processes speech and adjusts the resampling ratio using driver queue depth. The single producer writes 48 kHz mono PCM16. A kernel-mode capture driver publishes the recording endpoint. |

## Verification

`make test` runs the macOS session, callback and sound tests, exercises the HAL plug-in in a host process, and compares five deterministic signals against commit `701d4de`. The portable runner checks all 480,000 samples at their original positions with tolerance of two signed 16-bit PCM counts. It alternates in-place and separate buffers across five callback sizes.

On a Mac with the driver installed, quit the menu-bar app before injecting test tones. These commands check discovery, aggregate membership, simultaneous recording, stop, restart, and producer loss.

```sh
macos/driver/tests/live.sh discover
macos/tests/route.sh
python3 macos/driver/tests/live-test.py
```

For a listening check, start RadioMic, open **QuickTime Player → New Audio Recording**, select **RadioMic Microphone**, and lower monitoring volume. Speak quietly, pause briefly mid-sentence, then pause longer than the configured interval. Listen for a clear first syllable and one full release. Repeat through a call app to check its noise suppression. Clean installation, upgrade, playback isolation, 30-minute real-device calls and Windows Secure Boot checks are in the [release test plan](docs/virtual-microphone-plan.md).

## GitHub Actions installers

Run the **Build installers** workflow manually from the GitHub Actions tab to build and upload installers. The macOS package uses ad hoc app and driver signatures and has no installer signature or notarization.

The Windows artifact is a development installer. Each workflow run signs its driver with a new test certificate. If setup reports `0x800B0109`, Windows does not trust the signing root. Download and extract the full `RadioMic-windows-x64-test-signed` artifact from the RadioMic Actions run that produced your installer.

On your Windows **test PC**, open PowerShell as Administrator in the extracted artifact's top-level folder. Import that build's certificate into both Local Machine stores, then rerun setup. [Microsoft test certificate instructions](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/installing-a-test-certificate-on-a-test-computer)

```powershell
$cert = (Resolve-Path '.\windows\driver\dist\RadioMic-CI-Test.cer' -ErrorAction Stop).Path
Import-Certificate -FilePath $cert -CertStoreLocation Cert:\LocalMachine\Root -ErrorAction Stop
Import-Certificate -FilePath $cert -CertStoreLocation Cert:\LocalMachine\TrustedPublisher -ErrorAction Stop
& '.\dist\windows\RadioMic-test-x64.exe'
```

Loading this driver also requires Windows test-signing mode and a restart after enabling it. Secure Boot policy can block test-signing mode. For a regular Windows PC with Secure Boot enabled, use a release with a Microsoft-signed driver. [Microsoft test-signing documentation](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option)
