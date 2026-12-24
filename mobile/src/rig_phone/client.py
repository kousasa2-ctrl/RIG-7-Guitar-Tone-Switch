"""Rig-phone — сетевой клиент управления (3 режима: Internet, LAN, Bluetooth-совместимый).

Протокол RG01 (magic + LE u32 + JSON) совместим с C++-мостом rig pk:
- 8071 WebSocket /ws/control — команды RigCommandBus, push engine.state;
- 8072 WebSocket /ws/audio — PCM s16le (base64 в JSON), 48 кГц стерео;
- 8073 TCP — ping/RTT.

Протокол ищется в дереве репозитория относительно этого файла
(legacy_python/src/rigpk/net_proto.py); если не найден — встроенный
компактный фолбэк с той же проводной совместимостью.
"""
from __future__ import annotations

import base64
import json
import socket
import struct
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

import numpy as np

from websockets.sync.client import connect


# ------------------------------------------------------------------ RG01 proto
class _BuiltinProto:
    """Компактная встроенная реализация net_proto (тот же формат на проводе)."""

    MAGIC = b"RG01"

    @staticmethod
    def pack_msg(msg):
        payload = json.dumps(msg, ensure_ascii=False).encode("utf-8")
        return _BuiltinProto.MAGIC + struct.pack("<I", len(payload)) + payload

    @staticmethod
    def unpack_msg(data):
        if len(data) < 8 or data[:4] != _BuiltinProto.MAGIC:
            return None, data
        (length,) = struct.unpack("<I", data[4:8])
        end = 8 + length
        if len(data) < end:
            return None, data
        try:
            return json.loads(data[8:end].decode("utf-8")), data[end:]
        except Exception:
            return None, data[end:]

    @staticmethod
    def cmd(op, **kw):
        return {"type": "cmd", "op": op, "ts": 0, "data": kw}

    @staticmethod
    def audio_frame(pcm_s16_bytes, rate=48000, channels=2, seq=0):
        return {
            "type": "audio",
            "ts": 0,
            "data": {
                "seq": seq,
                "rate": rate,
                "channels": channels,
                "bytes_len": len(pcm_s16_bytes),
                "pcm": base64.b64encode(pcm_s16_bytes).decode("ascii"),
            },
        }


def _load_proto():
    here = Path(__file__).resolve()
    for parent in here.parents:
        for cand in (parent / "legacy_python" / "src", parent / "rig pk" / "src"):
            if (cand / "rigpk" / "net_proto.py").is_file() and str(cand) not in sys.path:
                sys.path.insert(0, str(cand))
    try:
        from rigpk import net_proto as proto  # noqa: WPS433 (runtime path setup)
        return proto
    except Exception:
        return _BuiltinProto()


proto = _load_proto()
pack_msg = proto.pack_msg
unpack_msg = proto.unpack_msg
audio_frame = proto.audio_frame

try:
    from rigpk.config import BASE_DIR
except Exception:
    BASE_DIR = Path(__file__).resolve().parents[3]  # корень репозитория (E:\rig)

PHONE_DATA_DIR = Path(BASE_DIR) / "Rig-phone" / "data"
GUTAR_OUT_WAV = PHONE_DATA_DIR / "guitar_out.wav"
WAV_OUT_FILENAME = PHONE_DATA_DIR / "guitar_stream.wav"


@dataclass
class ConnectionInfo:
    mode: str = "internet"  # internet | lan | bluetooth
    host: str = "127.0.0.1"
    port: int = 8071
    connected: bool = False
    client_id: str = "phone-1"
    last_error: str = ""
    ping_rtt_ms: float | None = None
    ping_last_measured: float = 0.0

    def status(self):
        return {
            "mode": self.mode,
            "host": self.host,
            "port": self.port,
            "connected": self.connected,
            "client_id": self.client_id,
            "last_error": self.last_error,
            "ping_rtt_ms": self.ping_rtt_ms,
            "last_error": self.last_error,
        }


class PhoneClient:
    """Клиент для общения с C++-хостом rig pk (WS control/audio + TCP ping)."""

    def __init__(self, mode: str = "internet", host: str = "127.0.0.1", ws_port: int = 8071,
                 audio_port: int = 8072, tcp_port: int = 8073, client_id: str = "phone-1"):
        self.mode = mode
        self.host = host
        self.ws_port = ws_port
        self.audio_port = audio_port
        self.tcp_port = tcp_port
        self.client_id = client_id
        self.ws_control = None  # контрольный WS-канал
        self.ws_audio = None    # аудио WS-канал (guitar, return)
        self.tcp_client = None  # TCP (LAN-режим / ping)
        self._threads: list[threading.Thread] = []
        self.ping_lock = threading.Lock()
        self.state_cache: dict[str, Any] = {}
        self._state_lock = threading.Lock()
        self.guitar_samples = 0
        self.guitar_out_bytes = 0
        self.recording_files: list[str] = []
        # Callback-события (выставляются UI): on_state(state_dict),
        # on_rep(msg_dict). Вызываются из слушающих потоков.
        self.on_state: Callable[[dict], None] | None = None
        self.on_rep: Callable[[dict], None] | None = None
        self._send_lock = threading.Lock()
        self._audio_seq = 0
        self._closed = threading.Event()
        self._wav_lock = threading.Lock()
        self._local_record_writer = None
        self._local_record_path: Path | None = None
        self._local_record_samples = 0
        # Ожидающие request() ответы по orig_op.
        self._pending: dict[str, tuple[threading.Event, dict]] = {}
        self._pending_lock = threading.Lock()
        # Троттлинг param.set.
        self._param_last_send: dict[int, float] = {}
        self._param_pending: dict[int, float] = {}
        self._param_lock = threading.Lock()
        self.params_cache: list[dict] = []
        self.preset_load_result: dict | None = None

    # ------------------------------------------------------------------ connect
    def connect(self) -> dict:
        self._closed.clear()
        try:
            if self.mode == "lan":
                self._connect_tcp()
                self.ws_control = connect(f"ws://{self.host}:{self.ws_port}/ws/control?client_id={self.client_id}")
            else:
                # Internet + Bluetooth-совместимый режим: WS-соединения (два канала)
                self.ws_control = connect(f"ws://{self.host}:{self.ws_port}/ws/control?client_id={self.client_id}")
                self.ws_audio = connect(f"ws://{self.host}:{self.audio_port}/ws/audio?client_id={self.client_id}")
            self._start_listeners()
            return {"status": "connected", "mode": self.mode}
        except Exception as e:
            self._on_error(f"connect: {e}")
            return {"status": "error", "message": str(e)}

    def _connect_tcp(self):
        self.tcp_client = socket.create_connection((self.host, self.tcp_port), timeout=5.0)

    def _start_listeners(self):
        if self.ws_audio:
            t = threading.Thread(target=self._ws_audio_listener, daemon=True)
            t.start()
            self._threads.append(t)
        if self.ws_control:
            t = threading.Thread(target=self._ws_control_listener, daemon=True)
            t.start()
            self._threads.append(t)

    # ------------------------------------------------------------------ WS listeners
    def _ws_audio_listener(self):
        while not self._closed.is_set():
            try:
                raw = self.ws_audio.recv()
            except Exception:
                break
            if raw is None:
                break
            msg, _ = unpack_msg(raw)
            if msg and msg.get("type") == "audio":
                self._handle_returned_audio(msg["data"])

    def _ws_control_listener(self):
        while not self._closed.is_set():
            try:
                raw = self.ws_control.recv()
            except Exception:
                break
            if raw is None:
                break
            try:
                if isinstance(raw, str):
                    raw = raw.encode("utf-8")
                msg, _ = unpack_msg(raw)
                if not msg:
                    continue
                self._handle_control_msg(msg)
            except Exception:
                pass

    def _handle_control_msg(self, msg: dict):
        mtype = msg.get("type")
        data = msg.get("data") or {}
        value = data.get("value") if isinstance(data, dict) else None
        # Кэш состояния: сливаем dict-значения rep (push engine.state и ответы команд).
        if mtype == "rep" and isinstance(value, dict):
            with self._state_lock:
                self.state_cache.update(value)
        # Завершаем ожидающий request() по orig_op.
        orig_op = data.get("orig_op") if isinstance(data, dict) else None
        if orig_op:
            with self._pending_lock:
                pending = self._pending.get(orig_op)
            if pending is not None:
                pending[1]["data"] = data
                pending[0].set()
        # Пользовательские callback-и (UI) — вне локов, ошибки глушим.
        if self.on_rep is not None:
            try:
                self.on_rep(msg)
            except Exception:
                pass
        if mtype == "rep" and isinstance(value, dict) and self.on_state is not None:
            try:
                self.on_state(value)
            except Exception:
                pass

    def _handle_returned_audio(self, data: dict):
        """Единая обработка возвращаемого PCM (поток слушателя аудио)."""
        pcm = base64.b64decode(data.get("pcm", ""))
        if not pcm:
            return
        with self._wav_lock:
            self.guitar_out_bytes += len(pcm)
            try:
                PHONE_DATA_DIR.mkdir(parents=True, exist_ok=True)
                with open(PHONE_DATA_DIR / "guitar_out.raw", "ab") as f:
                    f.write(pcm)
            except Exception:
                pass
            writer = self._local_record_writer
            if writer is not None:
                try:
                    writer.writeframes(pcm)
                    self._local_record_samples += len(pcm) // 2
                except Exception:
                    pass

    def _save_to_wav(self, pcm: bytes):
        # Совместимость со старым именем: запись ведёт _handle_returned_audio.
        self._handle_returned_audio({"pcm": base64.b64encode(pcm).decode("ascii")})

    # ------------------------------------------------------------------ control
    def _on_error(self, err: str):
        pass

    def _send_ws(self, ws, payload: bytes):
        with self._send_lock:
            ws.send(payload)

    def send_audio_ws(self, pcm_bytes: bytes, seq: int | None = None, rate: int = 48000, channels: int = 2) -> None:
        """Потокобезопасная отправка PCM на 8072; seq монотонный, если не задан явно."""
        if not self.ws_audio:
            return
        with self._send_lock:
            if seq is None:
                seq = self._audio_seq
                self._audio_seq += 1
            frame = audio_frame(pcm_bytes, rate, channels, seq)
            self.ws_audio.send(pack_msg(frame))

    def send_audio_tcp(self, pcm_bytes: bytes):
        if self.tcp_client:
            self.tcp_client.sendall(pcm_bytes)

    def cmd(self, op: str, **data) -> dict:
        if self.ws_control:
            self._send_ws(self.ws_control, pack_msg(proto.cmd(op, **data)))
            return {"ok": True, "sent": op}
        return {"error": "no control connection"}

    def request(self, op: str, timeout: float = 5.0, **data) -> dict | None:
        """(cmd + ожидание rep по orig_op) -> data.value или None по таймауту."""
        if not self.ws_control:
            return None
        event = threading.Event()
        holder: dict = {}
        with self._pending_lock:
            self._pending[op] = (event, holder)
        try:
            self.cmd(op, **data)
            if not event.wait(timeout):
                return None
            rep_data = holder.get("data") or {}
            value = rep_data.get("value")
            return value if isinstance(value, dict) else rep_data
        finally:
            with self._pending_lock:
                self._pending.pop(op, None)

    # -- пресеты / параметры / состояние (RigCommandBus) --
    def server_state(self) -> dict:
        value = self.request("engine.state")
        if value is not None:
            return value
        with self._state_lock:
            return dict(self.state_cache)

    def list_presets(self) -> list[dict]:
        value = self.request("preset.list", timeout=10.0)
        if value and isinstance(value.get("presets"), list):
            return value["presets"]
        with self._state_lock:
            presets = self.state_cache.get("presets", [])
            return presets if isinstance(presets, list) else []

    def load_preset(self, path: str | None = None, name: str | None = None) -> dict | None:
        """preset.load; после успеха автоматически подтягивает param.list."""
        data: dict[str, Any] = {}
        if path:
            data["path"] = path
        if name:
            data["name"] = name
        if not data:
            return None
        value = self.request("preset.load", timeout=15.0, **data)
        self.preset_load_result = value
        if value is not None:
            self.list_params()
        return value

    def list_params(self) -> list[dict]:
        value = self.request("param.list", timeout=10.0)
        if value and isinstance(value.get("params"), list):
            self.params_cache = value["params"]
            return self.params_cache
        return self.params_cache

    def get_param(self, param_id: int) -> dict | None:
        return self.request("param.get", timeout=5.0, id=param_id)

    def param_set(self, param_id: int, value: float, throttle_ms: float = 40.0) -> dict:
        """param.set с троттлингом перетаскивания; финал — param_set_final()."""
        now = time.monotonic()
        with self._param_lock:
            last = self._param_last_send.get(param_id, 0.0)
            if throttle_ms > 0 and (now - last) * 1000.0 < throttle_ms:
                self._param_pending[param_id] = value
                return {"throttled": True, "id": param_id, "value": value}
            self._param_last_send[param_id] = now
            self._param_pending.pop(param_id, None)
        return self.cmd("param.set", id=param_id, value=value)

    def param_set_final(self, param_id: int, value: float) -> dict:
        """Финальная отправка на отпускании ползунка (без троттлинга)."""
        with self._param_lock:
            self._param_last_send[param_id] = time.monotonic()
            self._param_pending.pop(param_id, None)
        return self.cmd("param.set", id=param_id, value=value)

    def set_toggle(self, name: str, on: bool | None = None, value: str = "") -> dict | None:
        data: dict[str, Any] = {"toggle": name, "value": value}
        if on is not None:
            data["on"] = on
        return self.request("engine.set_toggle", timeout=5.0, **data)

    # -- Presets (RG01 sync) --
    def preset_next(self) -> dict | None:
        return self.request("preset.next", timeout=10.0)

    def preset_prev(self) -> dict | None:
        return self.request("preset.prev", timeout=10.0)

    def preset_toggle_favorite(self, path: str = "") -> dict | None:
        data = {"path": path} if path else {}
        return self.request("preset.toggle_favorite", timeout=5.0, **data)

    # -- Gains / routing --
    def set_input_gain_db(self, db: float) -> dict | None:
        return self.request("engine.set_toggle", timeout=5.0, toggle="input_gain_db", db=float(db))

    def set_output_gain_db(self, db: float) -> dict | None:
        return self.request("engine.set_toggle", timeout=5.0, toggle="output_gain_db", db=float(db))

    def set_input_mode(self, mode: str) -> dict | None:
        # mode: "L" | "Stereo" | "R"
        return self.request("engine.set_toggle", timeout=5.0, toggle="input_mode", value=str(mode))

    # -- Virtual guitar (phone fretboard -> PC engine) --
    def vguitar_note_on(self, string_idx: int, fret: int, midi_pitch: int, velocity: float = 0.85) -> dict:
        return self.cmd("vguitar.note_on", stringIdx=int(string_idx), fret=int(fret), midiPitch=int(midi_pitch), velocity=float(velocity))

    def vguitar_note_off(self, string_idx: int) -> dict:
        return self.cmd("vguitar.note_off", stringIdx=int(string_idx))

    def vguitar_all_off(self) -> dict:
        return self.cmd("vguitar.all_off")

    # -- Metronome --
    def metronome_set(self, *, enabled: bool | None = None, bpm: float | None = None, beats_per_bar: int | None = None, volume: float | None = None) -> dict | None:
        data: dict[str, Any] = {}
        if enabled is not None: data["enabled"] = bool(enabled)
        if bpm is not None: data["bpm"] = float(bpm)
        if beats_per_bar is not None: data["beatsPerBar"] = int(beats_per_bar)
        if volume is not None: data["volume"] = float(volume)
        return self.request("metronome.set", timeout=5.0, **data)

    def metronome_tap(self) -> dict | None:
        return self.request("metronome.tap", timeout=5.0)

    def ping(self) -> dict:
        """RTT к хосту: время соединения с TCP хостом (LAN), или ICMP при отсутствии сессии."""
        t0 = time.monotonic()
        try:
            with socket.create_connection((self.host, self.tcp_port), timeout=2.0):
                rtt = (time.monotonic() - t0) * 1000
                self.ping_rtt_ms = round(rtt, 1)
                return {"rtt_ms": self.ping_rtt_ms}
        except Exception as e:
            return {"error": str(e)}

    def state(self) -> dict:
        self.cmd("state")
        with self._state_lock:
            return dict(self.state_cache)

    def presets(self) -> list:
        self.cmd("presets")
        with self._state_lock:
            presets = self.state_cache.get("presets", [])
            return presets if isinstance(presets, list) else []

    # ------------------------------------------------------------------ controls
    def play(self, track_id=None) -> dict:
        return self.cmd("player", op="play", track_id=track_id)

    def pause(self) -> dict:
        return self.cmd("player", op="pause")

    def resume(self) -> dict:
        return self.cmd("player", op="resume")

    def next(self) -> dict:
        return self.cmd("player", op="next")

    def previous(self) -> dict:
        return self.cmd("player", op="previous")

    def stop_player(self) -> dict:
        return self.cmd("player", op="stop")

    def status_player(self) -> dict:
        return self.cmd("player", op="status")

    def record_start(self) -> dict:
        return self.cmd("recorder", op="start")

    def record_stop(self) -> dict:
        return self.cmd("recorder", op="stop")

    def record_files(self) -> list:
        self.cmd("recorder", op="files")
        return self.recording_files

    def disconnect(self):
        self._closed.set()
        for ws in (self.ws_control, self.ws_audio):
            if ws:
                try:
                    ws.close()
                except Exception:
                    pass
        if self.tcp_client:
            try:
                self.tcp_client.close()
            except Exception:
                pass
            self.tcp_client = None
        for t in self._threads:
            t.join(timeout=2.0)
        self._threads.clear()
        self.ws_control = None
        self.ws_audio = None

    # ------------------------------------------------------------------ phone-side recording
    def start_local_record(self, path: str | None = None) -> dict:
        """Запись гитарного возврата на телефон (WAV; статический заголовок записывается на stop)."""
        import wave

        PHONE_DATA_DIR.mkdir(parents=True, exist_ok=True)
        path = Path(path) if path else (PHONE_DATA_DIR / "phone_recording.wav")
        with self._wav_lock:
            writer = wave.open(str(path), "wb")
            writer.setnchannels(2)
            writer.setsampwidth(2)
            writer.setframerate(48000)
            self._local_record_writer = writer
            self._local_record_path = path
            self._local_record_samples = 0
        return {"status": "recording", "path": str(path)}

    def stop_local_record(self) -> dict:
        with self._wav_lock:
            writer = self._local_record_writer
            path = self._local_record_path
            samples = self._local_record_samples
            self._local_record_writer = None
            if writer is not None:
                try:
                    writer.writeframes(b"")
                    writer.close()
                except Exception:
                    pass
        return {"status": "stopped", "path": str(path) if path else None,
                "samples": samples}


class PhoneClientRemote(PhoneClient):
    """Internet-режим: WebRTC хост-сторона (pc веб-хост, используется во всех режимах, если доступен)."""

    def __init__(self, signaling_url: str = "ws://127.0.0.1:8086/signaling"):
        super().__init__(mode="internet")
        self.signaling_url = signaling_url
