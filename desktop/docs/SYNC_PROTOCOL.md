# rig pk sync protocol (PC host <-> Android client)

Status: specification aligned with the existing legacy service
(`legacy_python/src/rigpk/net_server.py`, `net_proto.py`, `bt_host.py`,
`webrtc_host.py`) and the C++ host parameter map. The C++ host itself does
not embed a network server yet; transport lives in the Python service
layer next to the C++ `rig_pk.exe`. Moving the server into the C++ host
(Winsock) is a follow-up milestone.

## State model (single source of truth on the PC)

```json
{
  "preset": {"name": "12 Bit Blues", "path": "Rack Presets/12 Bit Blues.ngrr"},
  "params": {"A": 0.895, "G": 1.0, "T": 0.1, "MV": 1.0},
  "favorites": {"<preset path>": 0},
  "engine": {"on": true, "mode": "Vst3Process|Bypass|TestTone",
             "inputConfig": "LeftMono|Stereo|RightMono",
             "inputGainDb": 0.0, "outputGainDb": 0.0,
             "gate": {"enabled": true, "thresholdDb": -40.0},
             "limiter": true},
  "tools": {"tuner": false, "metronome": false, "looper": false}
}
```

Parameter mapping to the live NI controller (verified):
A=257 (Rack Input Gain), G=258, T=259, MV=260 (Rack Master Volume).
Macros/tuner/metronome/loop internals live inside the embedded NI
editor; the host mirrors only the toggle-level state above until the
plug-in exposes deeper state.

## Channels

1. **LAN (primary, low latency).** WebSocket control on port 8071
   (commands: `preset_switch`, `params`, `engine_state`, `ping`) and
   TCP audio frames on 8073 with a small jitter buffer. Suitable for
   rehearsal/live playing on one network.
2. **Internet (remote).** Same control protocol over TLS/WebSocket
   (relay or VPN); audio via WebRTC (existing `webrtc_host`, port 8079)
   with adaptive jitter buffering, TCP audio (8073) as fallback.
   Expect higher latency; not suitable for tight live playing.
3. **Bluetooth.** Control/state only (BLE GATT-style notifications:
   preset change, parameter changes, engine on/off). Raw guitar audio
   over BLE is not feasible (throughput/codec/latency limits) and is
   explicitly out of scope; A2DP is output-only and not a transport
   for this protocol. The existing `bt_host.py` is a stub.

## Android client

`Rig-phone` (Flet app) is the current client: flat dark theme
(#121316 base, #00D4FF accent, no emoji), preset list, device/level
controls. It speaks the same command names (`preset_switch`, `params`,
`engine_state`) so PC presets (including Favorites tags) stay in sync
with the C++ host.
