# RIG-7 Guitar Tone Switch

**RU | [EN below](#english)**

## Описание

RIG-7 — это локальный стек для управления гитарным тоном и дистанционного управления:

- **`/desktop` (rig pk)** — Windows-хост на C++20 (DX11 + Dear ImGui), работающий как хост для VST3-плагина **Guitar Rig 7**. Включает rack/пресеты, тюнер (YIN/CMNDF), аудио-движок (WASAPI/miniaudio), RG01-мост (Wi‑Fi/BT) для управления с телефона.
- **`/mobile` (Rig-phone)** — мобильный клиент (Android, Kotlin + Jetpack Compose + Gradle) для управления пресетами/параметрами/тюнером/метрономом и аудио-мостом по локальной сети (и BT RFCOMM для команд).

> ⚠️ Проект **не содержит** проприетарные файлы Native Instruments. Для работы desktop-хоста нужен **легально установленный** `Guitar Rig 7.vst3` (Native Instruments).

## Скриншоты

### ПК-хост (rig pk, ImGui)

| Главный экран | Аудио/пресеты |
|---|---|
| ![PC host](docs/screenshots/pc-host-menu.png) | ![PC host amps](docs/screenshots/pc-host-amps.png) |

## Структура репозитория

```text
/desktop   - C++20 Windows host (rig pk): src/, tests/, assets/, CMakeLists.txt
/mobile    - Mobile client (Rig-phone): Android app (Kotlin/Compose + Gradle), build scripts
/docs      - Documentation / architecture notes
/docs/screenshots  - Скриншоты интерфейса
```

## Быстрый запуск (готовый релиз)

1. Скачайте `rig_pk_win64.zip` из [Releases](../../releases) и распакуйте.
2. Убедитесь, что на ПК легально установлен **Guitar Rig 7** (VST3).
3. Запустите `rig_pk.exe`.
4. Установите `rig-phone.apk` на Android-устройство и подключитесь к ПК по локальной сети (тот же Wi‑Fi).

## Сборка desktop (Windows, C++20)

Требования:
- Windows 10/11 x64
- Visual Studio 2022 (MSVC) + CMake 3.20+
- Легально установленный Guitar Rig 7 VST3

Сборка:

```powershell
cd desktop
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Запуск тестов:

```powershell
.\build\Release\rig_pk_tests.exe
.\build\Release\rig_pk.exe --smoke-ui
```

> Примечание: `desktop/third_party/vst3sdk` должен присутствовать (исходники VST3 SDK). Если SDK не включён в ваш checkout, разместите VST3 SDK в `desktop/third_party/vst3sdk`.

## Сборка mobile (Android)

Требования:
- JDK 17
- Android SDK / Gradle 8.14+

```powershell
cd mobile
# при наличии wrapper: .\gradlew :app:assembleDebug
# либо системный gradle:
gradle :app:assembleDebug
```

APK: `mobile/app/build/outputs/apk/debug/app-debug.apk`

## Архитектура (кратко)

- **Audio/RT:** WASAPI/miniaudio callback, без аллокаций/мьютексов/IO в аудио-потоке; lock-free SPSC ring buffers.
- **VST3 host:** загрузка Guitar Rig 7, пресеты `.ngrr`, кэш состояний VST3.
- **Tuner:** `rig::tuner::TunerCore` (RT-safe push ring + background processing, YIN/CMNDF/median/hysteresis), RG01 `tuner_state`.
- **RG01 bridge:** WebSocket/TCP control + audio bridge, BT RFCOMM (команды), телеметрия состояния.

## Безопасность / Legal

- Не коммитьте и не публикуйте проприетарные бинарники NI (`Guitar Rig 7.vst3`), дампы, логи, личные пресеты/кэши.
- Используйте проект только с легально установленными продуктами Native Instruments.

---

## English

RIG-7 is a local guitar-tone control stack:

- **`/desktop` (rig pk)** — C++20 Windows host (DX11 + Dear ImGui) that hosts the **Guitar Rig 7** VST3 plugin. Includes rack/presets, tuner (YIN/CMNDF), WASAPI/miniaudio audio engine, and an RG01 bridge (Wi‑Fi/BT) for phone control.
- **`/mobile` (Rig-phone)** — mobile client (Android, Kotlin + Jetpack Compose + Gradle) for presets/params/tuner/metronome control and audio bridge over LAN (and BT RFCOMM for commands).

> ⚠️ This project **does not include** Native Instruments proprietary files. You must have a **legally installed** `Guitar Rig 7.vst3`.

### Quick start (release)

1. Download `rig_pk_win64.zip` from [Releases](../../releases) and extract it.
2. Make sure Guitar Rig 7 (VST3) is legally installed on your PC.
3. Run `rig_pk.exe`.
4. Install `rig-phone.apk` on Android and connect to the PC over the same Wi‑Fi network.

### Build desktop

Requirements: Windows 10/11 x64, Visual Studio 2022 (MSVC), CMake 3.20+, legally installed Guitar Rig 7 VST3.

```powershell
cd desktop
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

### Build mobile

Requirements: JDK 17, Android SDK, Gradle 8.14+.

```powershell
cd mobile
gradle :app:assembleDebug
```

### License

See `LICENSE`.
