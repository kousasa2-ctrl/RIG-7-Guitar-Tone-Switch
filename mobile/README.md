# Rig-phone — Android-демонстратор двусторонней связи PC<->телефон

Flat-design Flet-приложение (Flet 0.84): пресеты, плеер/минусовки, запись, статус + пинг.

## Запуск

```powershell
cd 'E:\rig\Rig-phone\src'
python -m rig_phone.main
```

Или скрипт: `E:\rig\Rig-phone\scripts\run_phone.ps1`.

Перед запуском: запустить rig pk (`E:\rig\rig pk`).

## Режимы

| Режим | Перенос | Инструмент |
|---|---|---|
| Internet | WS/TCP | WS control+audio (8071/8072), TCP audio (8073), также WebRTC (PhoneWebRTCClient, E2E-проверен) |
| LAN | TCP | TCP ping + control |
| Bluetooth | WS-бридж (RFCOMM-совместимый мост) | WS control+audio |

## Функции

- Переключение пресетов (Rack Presets из rig pk)
- Управление плеером/минусовками (play/pause/next/prev/stop)
- Запись аудио: на ПК (через ПК-запись) и на телефоне (запись возвращенного гитарного потока в WAV)
- Статус соединения + график пинга
- Guitar audio: phone принимает обработанный гитарный звук (тонастройка + DSP на хосте);
  возвращенный гитарный поток доступен как WAV (чтобы потом воспроизводить плеером/менеджером телефона)

## Тесты (4/4 зелёных)

```
cd 'E:\rig\Rig-phone'
python -m unittest discover -s tests -v
```

- `test_client.py` — WS-эхо + PhoneClient (connect/cmd/proto)
- `test_webrtc_client.py` — rig pk WebRTC хост + PhoneWebRTCClient (Node signaling, ICE, session)
