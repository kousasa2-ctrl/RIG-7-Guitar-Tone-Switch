"""Rig-phone — тесты сетевого клиента (мокинг WS к локальному WebSocket-эхо-серверу)."""
from __future__ import annotations

import os
import sys
import threading
import time
import unittest
from pathlib import Path

os.environ.setdefault("GUITAR_RIG_PK_MUSIC", r"E:\rig\rig pk\data\music")
_TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(_TESTS_DIR, "..", "src"))
_REPO_ROOT = os.path.dirname(os.path.dirname(_TESTS_DIR))
for _cand in (os.path.join(_REPO_ROOT, "legacy_python", "src"),
              os.path.join(_REPO_ROOT, "rig pk", "src")):
    if os.path.isdir(_cand):
        sys.path.insert(0, _cand)

from websockets.sync.server import serve as ws_serve
from websockets.sync.client import connect
try:
    import rigpk.net_proto as proto
except Exception:
    from rig_phone.client import proto  # встроенный RG01-фолбэк клиента
from rig_phone.client import PhoneClient


def json_ok(obj):
    import json
    return json.dumps(obj)


class WSEchoServer:
    """Локальный WS-эхо-сервер: принимает WS-соединения и эхо-возвращает пришедшие пакеты."""

    def __init__(self, port: int = 18100):
        self.server = ws_serve(self._handle, "127.0.0.1", port)
        self.port = port
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def start(self):
        self._thread.start()

    @staticmethod
    def _handle(websocket):
        try:
            for raw in websocket:
                websocket.send(raw)
        except Exception:
            pass

    def stop(self):
        if self.server:
            self.server.shutdown()


class TestPhoneClient(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.echo = WSEchoServer(18100)
        cls.echo.start()
        time.sleep(0.3)

    @classmethod
    def tearDownClass(cls):
        cls.echo.stop()

    def test_connect_and_receive(self):
        c = PhoneClient(mode="internet", host="127.0.0.1", ws_port=18100, audio_port=18100, tcp_port=18100)
        res = c.connect()
        self.assertEqual(res.get("status"), "connected")
        time.sleep(0.3)

    def test_cmd_send(self):
        c = PhoneClient(mode="internet", host="127.0.0.1", ws_port=18100, audio_port=18100, tcp_port=18100)
        c.connect()
        out = c.cmd("state")
        self.assertIn("ok", out)

    def test_proto_roundtrip(self):
        pcm = b"\x00\x01\x02\x03"
        f = proto.audio_frame(pcm, rate=48000, channels=2, seq=7)
        msg, rest = proto.unpack_msg(proto.pack_msg(f))
        self.assertEqual(msg["data"]["seq"], 7)
        self.assertEqual(msg["data"]["bytes_len"], len(pcm))


class FakeBusServer:
    """Мини-сервер, отвечающий rep-ами RigCommandBus на preset/param/engine op-ы."""

    def __init__(self, port: int = 18200):
        self.port = port
        self.params = {260: 0.5}
        self.set_calls = []
        self.server = ws_serve(self._handle, "127.0.0.1", port)
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def start(self):
        self._thread.start()

    def stop(self):
        if self.server:
            self.server.shutdown()

    def _handle(self, websocket):
        try:
            for raw in websocket:
                if isinstance(raw, str):
                    raw = raw.encode("utf-8")
                msg, _ = proto.unpack_msg(raw)
                if not msg or msg.get("type") != "cmd":
                    continue
                op = msg.get("op")
                data = msg.get("data") or {}
                ok, value = True, None
                if op == "preset.load":
                    value = {"path": data.get("path", ""), "loaded": True,
                             "cached": False, "assembled": True, "needs_capture": False}
                elif op == "preset.list":
                    value = {"presets": [{"name": "Fake", "path": "E:/Fake.ngrr", "current": True}],
                             "current": "E:/Fake.ngrr", "count": 1}
                elif op == "param.list":
                    value = {"params": [
                        {"id": 260, "title": "Rack Master Volume", "value": self.params[260],
                         "value_string": "-6.0 dB", "unit_id": 0, "master": True},
                        {"id": 17, "title": "P018", "value": 0.25,
                         "value_string": "25%", "unit_id": 0, "master": False},
                    ]}
                elif op == "param.set":
                    self.set_calls.append((data.get("id"), data.get("value")))
                    self.params[data.get("id")] = data.get("value")
                    value = {"id": data.get("id"), "value": data.get("value"), "applied": True}
                elif op == "param.get":
                    pid = data.get("id")
                    v = self.params.get(pid, 0.0)
                    value = {"id": pid, "value": v, "value_string": f"{v:.2f}"}
                elif op == "engine.state":
                    value = {"preset": {"path": "E:/Fake.ngrr", "name": "Fake", "favorite": True},
                             "presets": [{"name": "Fake", "path": "E:/Fake.ngrr", "current": True, "favorite": True,
                                          "instrument":["Guitar"],"type":["Distortion"],"character":["Distorted"],
                                          "amp":["Lead 800"],"genre":["Rock"],"author":["Someone"]}],
                             "modules": [{"name": "SuperAmp", "slot_index": 0, "bypass": False, "enabled": True,
                                          "param_id_min": 17, "param_id_max": 40}],
                             "cpu_percent": 3.0, "input_mode": "Stereo", "gate": True,
                             "limiter": True, "bypass": False, "test_tone": False,
                             "inputDb": -12.0, "outputDb": -6.0, "clipping": False,
                             "input_gain_db": -3.0, "output_gain_db": 0.0,
                             "tuner_state": {"active": True, "note": "E", "octave": 2, "cents": -3.5, "hz": 82.1},
                             "metronome": {"enabled": True, "bpm": 120, "beatsPerBar": 4, "volume": 0.5},
                             "telemetry": {"rttMs": 4.2, "jitterMs": 1.1, "packetLossPct": 0.0, "bitrateKbps": 256.0, "routeMode": "LAN Direct"}}
                elif op == "preset.toggle_favorite":
                    value = {"path": data.get("path","E:/Fake.ngrr"), "favorite": True}
                elif op == "preset.next":
                    value = {"path": "E:/Fake.ngrr", "name": "Fake"}
                elif op == "preset.prev":
                    value = {"path": "E:/Fake.ngrr", "name": "Fake"}
                elif op == "vguitar.note_on":
                    value = {"ok": True}
                elif op == "vguitar.note_off":
                    value = {"ok": True}
                elif op == "vguitar.all_off":
                    value = {"ok": True}
                elif op == "metronome.set":
                    value = {"ok": True}
                elif op == "metronome.tap":
                    value = {"ok": True}
                elif op == "engine.set_toggle":
                    value = {"toggle": data.get("toggle"), "ok": True, "on": data.get("on", True), "value": data.get("value","")}
                else:
                    ok = False
                rep_data = {"ok": ok, "orig_op": op}
                if value is not None:
                    rep_data["value"] = value
                websocket.send(proto.pack_msg({"type": "rep", "op": op, "ts": 0, "data": rep_data}))
        except Exception:
            pass


class TestBusApi(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bus = FakeBusServer(18200)
        cls.bus.start()
        time.sleep(0.3)

    @classmethod
    def tearDownClass(cls):
        cls.bus.stop()

    def _client(self):
        c = PhoneClient(mode="internet", host="127.0.0.1", ws_port=18200,
                        audio_port=18200, tcp_port=18200)
        res = c.connect()
        self.assertEqual(res.get("status"), "connected")
        return c

    def test_preset_load_assembled_and_params(self):
        c = self._client()
        try:
            value = c.load_preset(path="E:/presets/60s Crunch.ngrr")
            self.assertIsNotNone(value, "preset.load: нет ответа")
            self.assertTrue(value.get("assembled"), value)
            self.assertTrue(value.get("loaded"), value)
            params = c.params_cache
            self.assertTrue(params, "param.list не подтянулся после preset.load")
            master = [p for p in params if p.get("id") == 260]
            self.assertTrue(master and master[0].get("value_string"), params)
        finally:
            c.disconnect()

    def test_param_set_then_get(self):
        c = self._client()
        try:
            c.param_set(260, 0.75, throttle_ms=0)
            time.sleep(0.3)
            got = c.get_param(260)
            self.assertIsNotNone(got, "param.get: нет ответа")
            self.assertAlmostEqual(got.get("value", -1), 0.75, places=6)
        finally:
            c.disconnect()

    def test_param_set_throttle_and_final(self):
        c = self._client()
        try:
            self.bus.set_calls.clear()
            first = c.param_set(260, 0.6, throttle_ms=40)
            self.assertNotIn("throttled", first)
            second = c.param_set(260, 0.7, throttle_ms=40)
            self.assertTrue(second.get("throttled"), second)
            time.sleep(0.4)
            self.assertEqual(self.bus.set_calls, [(260, 0.6)])
            c.param_set_final(260, 0.8)
            time.sleep(0.4)
            self.assertEqual(self.bus.set_calls[-1], (260, 0.8))
        finally:
            c.disconnect()


class TestBusApiExtended(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bus = FakeBusServer(18201)
        cls.bus.start()
        time.sleep(0.3)

    @classmethod
    def tearDownClass(cls):
        cls.bus.stop()

    def _client(self):
        c = PhoneClient(mode="internet", host="127.0.0.1", ws_port=18201,
                        audio_port=18201, tcp_port=18201)
        res = c.connect()
        self.assertEqual(res.get("status"), "connected")
        return c

    def test_engine_state_enriched_fields(self):
        c = self._client()
        try:
            st = c.server_state()
            self.assertEqual(st.get("inputDb"), -12.0)
            self.assertEqual(st.get("outputDb"), -6.0)
            self.assertIn("tuner_state", st)
            self.assertEqual(st["tuner_state"]["note"], "E")
            self.assertEqual(st["metronome"]["bpm"], 120)
            self.assertEqual(st["telemetry"]["routeMode"], "LAN Direct")
            self.assertTrue(st["preset"]["favorite"])
            # categories
            p = st["presets"][0]
            self.assertEqual(p["amp"], ["Lead 800"])
            self.assertEqual(p["genre"], ["Rock"])
            self.assertEqual(p["instrument"], ["Guitar"])
        finally:
            c.disconnect()

    def test_preset_next_prev_favorite(self):
        c = self._client()
        try:
            self.assertIsNotNone(c.preset_next())
            self.assertIsNotNone(c.preset_prev())
            fav = c.preset_toggle_favorite("E:/Fake.ngrr")
            self.assertIsNotNone(fav)
            self.assertTrue(fav.get("favorite"))
        finally:
            c.disconnect()

    def test_vguitar_commands(self):
        c = self._client()
        try:
            self.assertEqual(c.vguitar_note_on(0, 5, 69, 0.8).get("ok"), True)
            self.assertEqual(c.vguitar_note_off(0).get("ok"), True)
            self.assertEqual(c.vguitar_all_off().get("ok"), True)
        finally:
            c.disconnect()

    def test_metronome_and_gains(self):
        c = self._client()
        try:
            r = c.metronome_set(enabled=True, bpm=100, beats_per_bar=4, volume=0.5)
            self.assertIsNotNone(r)
            self.assertEqual(c.metronome_tap().get("ok"), True)
            gi = c.set_input_gain_db(-6.0)
            go = c.set_output_gain_db(-1.5)
            self.assertIsNotNone(gi)
            self.assertIsNotNone(go)
        finally:
            c.disconnect()


if __name__ == "__main__":
    unittest.main(verbosity=2)
