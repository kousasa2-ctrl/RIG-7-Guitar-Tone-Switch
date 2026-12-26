# RIG PK — VST3 Host & Android Remote Controller for Guitar Rig 7

C++20 desktop host (ImGui + Win32/DirectX11) для Guitar Rig 7 VST3 с удалённым управлением с Android (Jetpack Compose). Предназначен для гитаристов: переключение пресетов, управление параметрами, аудиомост ПК↔телефон, встроенный тюнер и метроном.

## Скриншоты

### ПК-хост (ImGui)

| Главное меню | Настройки | Панель управления |
|---|---|---|
| ![PC host rack](docs/screenshots/pc-host-rack.png) | ![PC host settings](docs/screenshots/pc-host-settings.png) | ![PC host panel](docs/screenshots/pc-host-panel.png) |

## Возможности

- **VST3 Host** — загрузка и обработка Guitar Rig 7 (и любого другого VST3-плагина) через WASAPI
- **Переключение пресетов** — загрузка `.ngrr` пресетов NI Guitar Rig, сохранение состояния сессии (`.vst3state`)
- **Управление параметрами** — чтение и запись параметров плагина в реальном времени
- **Аудиомост** — передача PCM с телефона на ПК и обратно через WebSocket
- **Android-приложение** — Jetpack Compose UI, подключение по Wi-Fi LAN или Bluetooth (RFCOMM SPP)
- **Тюнер и метроном** — встроенные в desktop-приложение и дублируемые на телефоне
- **Виртуальная гитара** — симуляция грифа с нтами иmediation

## Стек технологий

- C++20, MSVC (static CRT /MT для портативности)
- ImGui (докинг, таблицы, виджеты)
- VST3 SDK (Steinberg) — хостинг плагинов
- Catch2 — юнит-тесты
- miniaudio, nlohmann_json, TSF
- Android: Kotlin, Jetpack Compose, OkHttp WebSockets, NSD/mDNS, AudioRecord/AudioTrack

## Сборка

### Desktop (Windows)

```bash
git clone https://github.com/kousasa2-ctrl/RIG-7-Guitar-Tone-Switch.git
cd RIG-7-Guitar-Tone-Switch/desktop
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

VST3 SDK подгружается автоматически через CMake `FetchContent`, если папка `desktop/third_party/vst3sdk` пуста или отсутствует.

Тесты (требуют `RIG_TEST_DATA_DIR` с Guitar Rig 7):

```bash
set RIG_TEST_DATA_DIR=C:\path\to\guitar-rig-7-content
cmake --build build --config Release --target rig_pk_tests
build\Release\rig_pk_tests.exe
```

Без `RIG_TEST_DATA_DIR` тесты, требующие Guitar Rig 7, пропускаются через `SKIP()` и `rig_pk_tests.exe` проходит на любой машине.

### Mobile (Android)

```bash
cd mobile
./gradlew assembleRelease
# → mobile/app/build/outputs/apk/release/app-release.apk
```

Требуется JDK 17 + Android SDK.

## CI/CD

При пуше тега `v*` GitHub Actions (`desktop/.github/workflows/release.yml` — см. корень репозитория) автоматически:
1. Собирает `rig_pk.exe` и `rig_pk_tests.exe` на `windows-latest`
2. Прогоняет тесты
3. Собирает APK на `ubuntu-latest` (JDK 17 + Android SDK)
4. Создаёт GitHub Release и прикрепляет артефакты

## Поддержка

Если у вас нет установленного Guitar Rig 7 — приложение работает в режиме TestTone (440 Гц sine) без плагина. Для полного функционала установите Guitar Rig 7 и укажите путь к контенту через `RIG_TEST_DATA_DIR`.
