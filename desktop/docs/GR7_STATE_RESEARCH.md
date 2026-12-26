# GR7 state research: .ngrr containers vs VST3 `-in-` streams

Night research, stage 2 (PC host control). All statements below are either
(1) read from open sources, (2) parsed byte-for-byte from files on this
machine by `scripts/inspect_vst3state.py`, or (3) decompiled in Ghidra
(both `Guitar Rig 7.exe` and `Guitar Rig 7.vst3` projects). No guesses.

## 1. Open-source knowledge (Step 1)

### NI container format (`hsin` / `DSIN`)
The open-source Rust project **ni-file** (github.com/gitter-badger/ni-file,
README + `src/ni.rs`, `src/cb.rs`, `src/offset.rs`, `src/deflate.rs`)
documents the shared NI container format used by Kontakt/FM8/Guitar Rig:

```
HSIN block:
  u64 segment_length | u32 unknown(=1) | "hsin" | u64 unknown(=1)
  16-byte checksum | u64 data_segment_length
  data[data_segment_length-8] | u32 parents | u32 child_count
  [12-byte unknown tag] [child HSIN blocks...]

DSIN node (inside a data segment):
  "DSIN" | u32 type/id | u32 unknown(=1) | u64 next_segment_size
  child_segment | data[node_id bytes...]     (id=1 is the terminator)
```

Compressed segments use a **custom LZ77** (not zlib): control bytes encode
literal runs (top 3 bits 000 → literal of `1+q` bytes) and back-references
(match lengths 3..8, or 9+extra byte; offset = `((q<<8)+byte+1)`), with the
first 11 bytes of the slice acting as the initial dictionary/output prefix.

`Ma5onic/ni-file` additionally documents **NISound** containers
(`RepositoryRoot → Preset → SoundInfoItem/EncryptionItem/...`), the newer
document-store format. Guitar Rig 7 VST3 state does not use NISound items;
it uses the older CS (Component Storage) `-in-` serialization below.

### VST3 preset/state synchronization (Steinberg docs)
Standard mechanisms a host uses, and what GR7 actually exposes:

| Mechanism | GR7 behaviour (verified in this project) |
|---|---|
| `IComponent::getState/setState` | Full DSP state as `-in-` stream (see §2). Restore order: component `setState`, then controller `setComponentState`, then controller `setState` (Steinberg Persistence doc). Our `Vst3Host::loadSessionState` does exactly this and then rescans parameters. |
| `IEditController::setComponentState` | Receives the same component stream so the controller can rebuild its parameter set; host must rescan `getParameterCount/getParameterInfo` afterwards (Steinberg). We do this in `refreshParameterCache()`. |
| `IProgramListData` | GR7 does **not** implement it (verified: no such interface string/behaviour in the .vst3; program lists are not the preset route). |
| `IUnitInfo` | Present in the binary (RTTI), but units carry no program lists we can drive; dynamic rack params report `unitId=0`. Not usable for preset loading. |
| `IMidiMapping` | Irrelevant to preset state. |
| `restartComponent(kParamStructureChanged)` | GR7's controller calls our `IComponentHandler::restartComponent` when its parameter structure changes; we set `paramStructureDirty` and refresh the cache in `applyOutputParams()`. |
| `IComponentHandler::performEdit` | Editor→host parameter changes arrive here; we queue them SPSC and apply on the UI thread with epsilon dedup. Host→engine uses `inputParameterChanges` inside `processBlock` plus `setParamNormalized`. Bidirectional sync is therefore already implemented in `Vst3Host`. |

## 2. Dump analysis (Step 2, `scripts/inspect_vst3state.py`)

### `.vst3state` (`-in-`) layout — fully parsed
```
offset 0   "-in-"
offset 4   u32 version = 2
offset 8   "#NI#CS#Document##NI#SoundShell#Sound#" (37 bytes)
offset 45  11 zero bytes
offset 56  u32 = 325 (constant across captures)
offset 60  chunks until EOF, each:
             "atad" (reversed "data") | u32 kind=2 |
             storedName[8] (reversed spelling, e.g. "tsrpbilz") |
             u32 compressed_len | u32 uncompressed_len | zlib stream
```
Chunk set/order (identical in every capture): `zlibssnd` (16 B fixed
payload, mirrored again at the end as `zlibSSND`), `zlibinfo` (1995 B XML,
**identical across presets** — not preset metadata), `zlibprst` (the preset
document, see below), `zlibguis` (1081 B `user_state` GUI XML, also
preset-independent). Only `zlibprst` is preset-specific.

`zlibprst` payload: 12-byte preamble `" LMX" | u32 1 | u32 xml_len`, then the
preset XML `<gr-instrument-chunk build-number="0" component-pack-id="1970496882"
framework-id="0" major-version="7" micro-version="2" minor-version="0"
preset-pack-id="1970496882" time="...">` — i.e. a **GR7-native re-serialization**
of the loaded rack (47013 XML bytes in both examined captures).

### `.ngrr` layout — fully parsed tree
Top HSIN (len = file size, 2 children) → child HSINs (one with 3 children,
one of those with 1 child). Every HSIN data segment starts with a DSIN chain.
Relevant DSIN nodes:
- **id=109**: data = 12 bytes of u32s + u64 length + **plain LMX preset XML**
  (`" LMX" | u32 1 | u32 xml_len | <gr-instrument-chunk build-number="96"
  major-version="6" ...>` — a GR6-era document, 37850 XML bytes for
  12 Bit Blues). Same LMX framing as the state prst chunk.
- **id=104**: another LMX-wrapped XML (3263 B for 12 Bit Blues).
- id=115: embeds a nested HSIN file (per ni-file docs this is the compressed
  segment family; in GR7 .ngrr files the preset document itself is stored
  plain in id=109).
- Other ids (101, 106, 108, 116, 118, 121): small metadata/index payloads.

### Comparison verdict
1. **Same document family, different generations.** State `zlibprst` XML and
   .ngrr DSIN109 XML share the `<gr-instrument-chunk>` schema and LMX framing,
   but the state version is GR7's expanded re-serialization (extra attributes
   `component-pack-id`/`framework-id`, sections `controllerdatabase-config`,
   `preset-ordering-collection`, `snapshots`, `uidatabase`,
   `realtimecontroldb`, ...; 47013 vs 37850 XML bytes). Byte-for-byte equality
   does **not** hold; a structural transplant is required, not a copy.
2. **Fixed template parts**: header (325 field), `zlibssnd`/`zlibSSND` (16 B),
   `zlibinfo` (1995 B), `zlibguis` (1081 B) are preset-independent.
3. **Deterministic assembly is feasible** (proven empirically, Step 4):
   transplanting the .ngrr DSIN109 LMX payload into a template stream's
   `zlibprst` chunk (other chunks copied verbatim, payload re-emitted as a
   valid zlib stream) yields a stream NI's own `setState` accepts: rack
   modules load, `getState()` grows to module-full size (~5.0–5.6 KB),
   dynamic parameter signature changes, DSP output changes (RMS/max_abs_diff).

## 3. Ghidra findings (Step 3, read-only)

Cross-build anchors (exe ↔ vst3, same code):
- `Engine::setState`: exe `FUN_140bcc9c0` ↔ vst3 RVA `0xb993a0` — internal
  engine state machine (state enum, flags at +0x388/+0x390, +0x90 state int,
  `NotificationData` broadcast). **Not** the VST3 stream parser. Strings
  `Engine::setState {}` / `Engine::setState - could not set state` are its
  log lines (vst3 VAs 0x189835c09 / 0x189841cef).
- `RackRepository` add/load: exe `FUN_14054a810` ↔ vst3 RVA `0x54d790`
  (`Could not load preset {}` at vst3 VA 0x189835b70; repository vftable
  `NI::RIG::NIS::RackRepository` constructed inside). Operates on live
  repository/browser C++ objects — not callable from the host.
- CS Document descriptor: exe `FUN_140a1eb30` copies `#NI#CS#Document#`
  (16 chars) at +0xb4, the document class name at +0xc4/+0xec, and validates
  the chunk-name tail marker `0x7a6c6962` (LE for `bilz` — the reversed
  `zlib` suffix seen in stored chunk names); failure sets error code 3 at
  +0xc. This matches the `-in-` writer/reader validation chain.
- Preset XML generation: exe `FUN_14004c6f0` writes the
  `gr-instrument-chunk` root element (string at 0x149875b54) and calls the
  version setter with (7, 0, 2, 0) — the GR7 document header attributes seen
  in dumps. The loaded preset is therefore re-serialized by NI on the next
  `getState`, which is why captured prst XML is GR7-shaped even when the
  source .ngrr is GR6-shaped.

Why raw `.ngrr` fed to `IComponent::setState` returned `kResultOk` but never
changed the rack (documented earlier, consistent with the above): the
component's stream reader expects the CS `-in-` document (magic, class name,
`atad` zlib chunks); an HSIN container does not yield a Sound document, the
reader builds/keeps an empty default document and still reports success at
the VST3 layer. Editor drops likewise only touched metadata (~9 bytes).

### Parameters
- Master section (verified live): 256 Preset Volume, 257 Rack Input Gain,
  258 Rack Gate On/Off, 259 Rack Gate Threshold, 260 Rack Master Volume.
- Dynamic rack parameters occupy IDs 17..256 (240 entries). With an empty
  rack NI reports placeholder titles (`P018`…) and `unitId=0`; after a real
  load the titles become readable and `restartComponent` fires, which is how
  the host knows to rescan via `getParameterInfo` (`refreshParameterCache`).
- Names/units for UI come from `ParameterInfo.title/shortTitle/units`;
  formatted values from `IEditController::getParamStringByValue`
  (`Vst3Host::paramValueString`, exposed via `GR7NativeApi::getParameterList`
  and RigCommandBus `param.list` as `value_string`).
- Sync paths (already in `Vst3Host`): host→engine via SPSC queue →
  `inputParameterChanges` in `processBlock` (+ `setParamNormalized`);
  engine→host via `IComponentHandler::performEdit` → SPSC out-queue →
  UI-thread apply with 1e-5 epsilon dedup; structure changes via
  `restartComponent` → dirty flag → cache refresh.

## 4. Branch decision

**Branch A implemented** in `GR7NativeApi::assembleStateFromNgrr` /
`ensurePresetCached` / `loadPresetFromFile`: pure host-side assembly
(HSIN/DSIN parse → LMX transplant → template `-in-` with the prst payload
recompressed as fixed-Huffman literal-only deflate; NI's reader rejects
stored-block streams in the headless component path, verified empirically),
loaded through the legal sequence `IComponent::setState` +
`IEditController::setComponentState`. No NI GUI interaction, no internal
calls, no synthesized input. Branch B (driving the NI browser) was not
needed and would also conflict with the VST3-API-only constraint; the
existing NI Full + auto-capture path remains as a fallback for presets
whose container shape ever fails to parse.

Verified on three previously uncached presets (C++ converter, editor-free
state load via `--test-state-audio`): 2 in the Streets (3601→4905 B,
5 modules, RMS 0.270→0.091, max_abs_diff 0.863), 4th Chill (3602→4912 B,
5 modules, RMS→0.277, max_abs_diff 1.131), 60s Crunch (3599→5571 B,
6 modules, RMS→0.187, max_abs_diff 1.058). Assembled streams parse back
with stock zlib and yield the identical prst payload SHA as the Python
prototype assembler.
