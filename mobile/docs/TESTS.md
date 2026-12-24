# Rig-phone — Тесты (4/4)

```
cd 'E:\rig\Rig-phone'
python -m unittest discover -s tests -v
```

- `tests/test_client.py` — WS-эхо-сервер + PhoneClient (connect/cmd/proto-roundtrip)
- `tests/test_webrtc_client.py` — rig pk WebRTC хост + PhoneWebRTCClient (Node signaling, ICE, handshake)

Интеграционные тесты снимоксф через локальный rig pk (PhoneClient -> rig pk WS) — добавить
как `test_pc_integration.py` (снимок: start_all, ping + cmd).

