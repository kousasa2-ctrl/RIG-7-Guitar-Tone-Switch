# RIG-7 Architecture

## Components

```text
+---------------------------+        RG01 (WS/TCP/BT RFCOMM)        +---------------------------+
|  Desktop Host (rig pk)    | <----------------------------------> |  Rig-phone (Android/PWA)  |
|  C++20 / DX11 / ImGui     |   presets/params/tuner/metronome     |  Compose UI / Python      |
|                           |   telemetry + audio bridge (LAN)      |                           |
+-------------+-------------+                                      +---------------------------+
              |
              | VST3 host (in-process)
              v
+---------------------------+
|  Guitar Rig 7.vst3        |
|  (legally installed, NI)  |
+---------------------------+
```

## Desktop (rig pk)
- **Audio engine:** miniaudio/WASAPI, RT callback (no alloc/mutex/syscall/IO in callback), SPSC rings.
- **VST3 hosting:** Guitar Rig 7 load/process, `.ngrr` presets, VST3 state cache.
- **Tuner:** `rig::tuner::TunerCore` (RT-safe audio ring push, background DSP, YIN/CMNDF, octave guard, hysteresis, cents history).
- **RG01 bridge:** control/state over WS/TCP and BT RFCOMM; periodic compact `engine.state`.

## Mobile (Rig-phone)
- Android Compose client (debug APK) for rack/presets/tuner/metronome/audio settings.
- Python/PWA prototype and protocol scripts.
- Local logging (`RigPhone` tag + local file) for connection/audio diagnostics.
