# ADR-033 | Audio device systems, ASIO and JACK

Status: implemented on `claude/project-thread-olyh7a` for AUDIO-003, with the owner's advance approval of December 19, 2026.

**Owner direction.** The owner asked for audio options that support several drivers: WASAPI, ALSA, ASIO4ALL, Windows DirectSound and others.

**Decision.** The Audio section of Settings keeps the JUCE device types as the audio system list.

- On Windows these are WASAPI shared ("Windows Audio"), exclusive and low latency, DirectSound, and now ASIO. ASIO covers ASIO4ALL, FlexASIO and vendor drivers. The build defines `JUCE_ASIO=1` with the ASIO SDK headers that JUCE 8.0.13 bundles. Steinberg licenses the SDK under its proprietary license or GPLv3; KJ uses the GPLv3 option, which AGPLv3 section 13 allows to combine with KJ. `-DKJ_AUDIO_ASIO=OFF` builds without it.
- On Linux these are ALSA, which also reaches PulseAudio and PipeWire through their ALSA plug-ins, and JACK when `jack/jack.h` is present at configure time. JUCE loads `libjack` at run time, so a build with JACK still starts without it.
- The chosen system, device, channels, rate and buffer are stored in the application settings and used when audio first opens. Since #171 a choice waits for Apply, a device that fails to open brings the previous one back, and Restore Defaults follows the system default again. A device that no longer exists falls back to the default output.
- Drivers with their own control panel, such as ASIO4ALL, show a Driver Control Panel button. Closing the panel restarts the device with its new settings.

**Consequences.** Windows distributions now include GPLv3-licensed ASIO headers, recorded in the third-party notices. ASIO devices are exclusive: KJ cannot share one with another ASIO host unless the driver allows it. Input selection waits for recording.
