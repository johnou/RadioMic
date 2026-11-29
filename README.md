# RadioMic

RadioMic sends your MacBook microphone through a two-way-radio voice effect and plays a short release click after each phrase. Callers hear both through BlackHole 2ch. A menu-bar icon opens the controls.

## Set up and run

1. Use macOS 14 or later. Building from source requires Xcode 15 or later with its command-line tools.
2. Install **BlackHole 2ch** separately. With Homebrew, run `brew install blackhole-2ch`. Alternatively, close audio apps and use the upstream 2ch installer. Restart if prompted. Check that **BlackHole 2ch** appears in Audio MIDI Setup. [BlackHole installation instructions](https://github.com/ExistentialAudio/BlackHole#installation-instructions)
3. From the project folder, run the following commands. The first runs the tests. The second builds and signs the local app bundle.

   ```sh
   make test
   make app
   open dist/RadioMic.app
   ```

4. Click the microphone icon in the menu bar. Press **Start** and allow microphone access. Wait for **On air** and check the device names and sample rate.
5. Open **System Settings → Sound → Input** and select **BlackHole 2ch**. Keep your speakers or headphones selected under **Output**. A calling app set to the system microphone now receives RadioMic. If it has its own microphone selector, choose **BlackHole 2ch** there. [Apple input settings](https://support.apple.com/guide/mac-help/mchlp2567/mac)
6. When finished, press **Stop**. To use your normal microphone again, select **MacBook Pro Microphone** in **Sound → Input**. Restore the microphone in any app where you selected BlackHole directly.

RadioMic starts stopped. Launch the bundle at the same location each time. Local builds use ad hoc signing. If macOS requests access again after a rebuild, allow the newly built app. To use your own signing identity, run `make app SIGN_IDENTITY="Apple Development: Your Name (TEAMID)"`.

## Adjust the sound

- **End-of-talk click** adds a 60 ms squelch. A low thump builds into a burst of static, then cuts off with a speaker tick. Turning it off preserves the radio voice.
- **Detection sensitivity** sets the speech threshold. Move right for a quieter voice. Move left if background noise keeps triggering clicks. The initial threshold is −42 dBFS RMS.
- **Silence interval** sets the pause that ends a phrase. The default is 450 ms. Increase it if you hear clicks between words.

The voice effect cuts bass and emphasizes consonants. Two short reflections model the hollow sound of a handheld speaker. A little static follows the voice level and falls silent between syllables. Louder peaks soften as the modeled speaker cone reaches its limit.

The voice stays live between phrases. The detector measures the physical mic before processing. Speech must cross the start threshold for 35 ms to arm a click. A lower release threshold keeps soft syllables in the same phrase. RadioMic synthesizes the release before streaming. Its rise and cutoff follow measurements from LukaCafuka’s recording of an ELBEX GT 410 handheld. [Reference recording](https://freesound.org/people/LukaCafuka/sounds/760245/) · [Release synthesizer](Sources/RadioDSP/RadioDSP.c)

## Recover the route

- **Microphone access blocked** — Open **System Settings → Privacy & Security → Microphone** and enable RadioMic. Reopen the app if macOS asks, then press **Start**.
- **BlackHole 2ch missing** — Confirm the 2ch driver appears in Audio MIDI Setup. RadioMic retries when the device appears. Use **Retry** to check immediately.
- **Built-in mic unavailable** — Open the MacBook lid and check **Sound → Input** for the built-in microphone.
- **On air but caller hears silence** — Check the calling app’s input device and microphone permission. In a separate recorder, select BlackHole 2ch and make a short recording.

RadioMic resolves the built-in mic and BlackHole by UID and creates a private Core Audio aggregate. The built-in microphone supplies the clock. BlackHole uses drift correction. RadioMic reads the physical mic channels and writes the mono mix to both BlackHole output channels. It requests 48 kHz when both devices support it and uses the negotiated rate. Stop releases the microphone and destroys the aggregate. Wake or device replacement builds a fresh route before processing resumes. [Apple aggregate-device clock settings](https://support.apple.com/guide/audio-midi-setup/ams094c7edb4/mac)

## Verify on a Mac

| Check | Procedure | Result from development |
| --- | --- | --- |
| Missing driver | Press Start on a Mac without BlackHole. Check the recovery message. | M4 Pro read-only HAL check found the built-in mic and reported missing BlackHole 2ch. |
| App launch | Open `dist/RadioMic.app` and click its menu-bar icon. | Signed arm64 bundle launched on M4 Pro. Visual control inspection timed out. |
| Voice, release, and routing | Run `make test`. | Tests cover speech coloration at two mic levels, release pitch and timing, channel mapping, and session recovery. |
| Aggregate creation and cleanup | Inspect the primary clock, drift correction, stream formats, and device UIDs before and after teardown. | Metadata-only check with the M4 Pro microphone and built-in speakers verified 48 kHz, mono input, stereo output, mic clock, and secondary drift correction. The private aggregate disappeared after teardown. System input and output selections stayed intact. |
| Capture and playback isolation | Set system input to BlackHole and output to headphones. In QuickTime Player, choose **File → New Audio Recording**, then select BlackHole 2ch. Leave recording monitor volume down. Play music through headphones while speaking. Record a quiet first syllable, a brief mid-phrase pause, and a long final pause. Listen back for the first syllable, radio tone, one full click, and absence of music. | Live recording pending. |
| Call with normal suppression | In a call using BlackHole, speak the same phrase. Ask the remote listener whether the voice and full click arrive. Record the call app, suppression setting, and their answer. | Remote listener result pending. |
| Call with reduced suppression | Repeat the call with noise suppression reduced or disabled, if available. Record the setting and whether the listener hears the click. | Remote listener result pending. |
| Stop, restart, and sleep | Stop mid-phrase. Check for silence at the receiver. Start again and wait silently. Repeat across sleep and wake. Verify no release sound until fresh speech ends. Check the macOS microphone indicator clears on Stop with other mic users closed. | Session transitions tested with simulated devices. Live capture pending. |
| Permission denial | Deny the first permission request. Follow the recovery message and start again. | Denial and late permission grants tested with simulated permission responses. macOS dialog check pending. |
| Sustained stream | Keep a BlackHole recording running for 30 minutes. Play it back for gaps. Compare voice-to-click timing at the start and end. In a call, compare end-to-end delay at both points with the receiver. | Offline callback check processed 30 minutes of synthetic audio at 48 kHz. All 900 phrases had one full click. First and last release offsets matched to the sample. All 86.4 million frames had identical left and right output. Live dropout and drift checks pending. |
