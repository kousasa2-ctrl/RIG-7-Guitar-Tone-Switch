# Rig-phone — Архитектура Android-приложения

```
Phone (Rig-phone) --WS-->rig pk:8071 (control: presets, player, recorder)
Phone <-> rig pk:8072 (guitar audio: uplink + return processed)
Phone ping -> rig pk:8073 (TCP RTT)
Internet mode: peerjs-compat signaling (ws://127.0.0.1:8086) + WebRTC (PhoneWebRTCClient)
```

Компоненты:
- `src\rig_phone\main.py` — Flet приложение, flat design
- `src\rig_phone\client.py` — PhoneClient (WS/LAN/Bluetooth), телефон-сид-рекордер (WAV)
- `src\rig_phone\webrtc_client.py` — PhoneWebRTCClient (aiortc, реальный WebRTC — phone dials + tracks)

## Протокол (единый с rig pk)

`rigpk\net_proto.py`: сообщения `cmd`/`rep` + audio-фреймы (base64 PCM)

## Плеер / запись

- Управление плеером/минусовками через `/ws/control` (`play`/`pause`/`next`/...)
- Плеер/минусовки: они же в `rig pk` — phone показывает `player.tracks`
- Bluetooth: RFCOMM-совместимый WS-бридж (`bt_host.py`), PC-сторона масштабируем

## WebRTC (интернет)

- `PhoneWebRTCClient` — aiortc: RTCPeerConnection телефона (offer), сигнализация через Node
  (PeerJS-совместимая), ICE trickle; E2E-тест: `tests/test_webrtc_client.py` (host + client loopback).

## Документация по сборке/тестам

- Тесты: `tests\` (WS echo, протокол, интеграция с rig pk)
- TODO: нативный Android WebRTC + Bluetooth (портативный); документация в README.
