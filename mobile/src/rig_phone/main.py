"""Rig-phone — Flat Design & Minimalism Android-демонстратор двусторонней связи ПК<->телефон.

Режимы:
- Internet (WS через интернет или LAN): PhoneClient(mode="internet").
- LAN: PhoneClient(mode="lan") — TCP + WebSocket control.
- Bluetooth: PhoneClient(mode="bluetooth") — WS-транспорт через RFCOMM-совместимый мост.

Функции: пресеты/параметры/состояние через RigCommandBus C++-хоста
(preset.list/load, param.list/set, engine.state/set_toggle), уровни IN/OUT,
CPU%, список модулей стойки, переключение bypass/gate/limiter/test_tone/input,
запись аудио на ПК/телефоне, статус соединения + пинг в реальном времени.
"""
from __future__ import annotations

import threading
import time

import flet as ft

from rig_phone.client import PhoneClient

ICONS = ft.icons.Icons  # прокси иконок Flet 0.84


def I(name: str):
    return getattr(ICONS, name)


class PhoneApp:
    def __init__(self, host: str = "127.0.0.1", ws_port: int = 8071):
        self.page: ft.Page | None = None
        self.host = host
        self.ws_port = ws_port
        self.client = PhoneClient(mode="internet", host=self.host, ws_port=self.ws_port)
        self.client.on_state = self._on_state_push
        self.presets: list[dict] = []
        self.tracks: list[dict] = []
        self.is_recording = False
        self._phone_recording_on = False
        self.running = False
        self.mode = "internet"
        self._preset_sig = None
        self._modules_sig = None
        self._params_sig = None
        self._search_text = ""
        self._current_preset_path = ""
        self._input_mode = "Stereo"

        # ---- UI controls ----
        self.status_dot = ft.Container(
            width=10, height=10, border_radius=5, bgcolor="#555",
        )
        self.status_text = ft.Text("Disconnected", size=12, color="#999")
        self.ping_value = ft.Text("--", size=14, weight=ft.FontWeight.BOLD)
        self.ping_bars = ft.Row(alignment="spaceBetween", expand=True)
        self.host_field = ft.TextField(label="IP ПК", value=self.host, width=170,
                                       on_submit=lambda _: self._connect())
        self.preset_search = ft.TextField(
            label="Поиск пресета", width=240,
            on_change=lambda e: self._on_search_changed(e.control.value or ""))
        self.preset_list = ft.ListView(expand=True, spacing=2)
        self.modules_list = ft.Column(spacing=2)
        self.levels_text = ft.Text("IN --  OUT --  CPU --%", size=12, color="#AAA")
        self.params_list = ft.Column(spacing=2)
        self.preset_status = ft.Text("", size=12, color="#AAA")
        self.ni_full_btn = ft.TextButton(
            ft.Text("Загрузить стойку через NI Full"),
            visible=False, on_click=lambda _: self._request_ni_full())
        self.player_buttons = ft.Row([
            ft.IconButton(I("SKIP_PREVIOUS_OUTLINED"), icon_color="#888", on_click=lambda _: self._prev()),
            ft.IconButton(I("PLAY_CIRCLE_FILL"), icon_color="#18BC8C", icon_size=44, on_click=lambda _: self._play()),
            ft.IconButton(I("SKIP_NEXT_OUTLINED"), icon_color="#888", on_click=lambda _: self._next()),
        ], alignment="center", expand=True)
        self.record_switch = ft.Switch(label="Запись на ПК", value=False, on_change=lambda _: self._toggle_recording())
        self.record_phone_switch = ft.Switch(label="Запись на телефоне", value=False, on_change=lambda _: self._toggle_phone_record())
        self.record_status = ft.Text("Recording: не ведется", size=12, color="#AAA")
        self.now_playing = ft.Text("Без трека", size=14, weight=ft.FontWeight.BOLD)
        self.track_list = ft.Column(spacing=2, expand=True)

        self.bypass_switch = ft.Switch(label="Bypass", value=False,
                                       on_change=lambda e: self.client.set_toggle("bypass", bool(e.control.value)))
        self.gate_switch = ft.Switch(label="Gate", value=False,
                                     on_change=lambda e: self.client.set_toggle("gate", bool(e.control.value)))
        self.limiter_switch = ft.Switch(label="Limiter", value=False,
                                        on_change=lambda e: self.client.set_toggle("limiter", bool(e.control.value)))
        self.test_tone_switch = ft.Switch(label="Test Tone", value=False,
                                          on_change=lambda e: self.client.set_toggle("test_tone", bool(e.control.value)))
        self.input_mode_row = ft.Row(spacing=2, controls=[])
        self._rebuild_input_mode_row()

        self.mode_btns = ft.Row([
            ft.TextButton(ft.Text("Internet"), on_click=lambda _: self._select_mode("internet")),
            ft.TextButton(ft.Text("LAN"), on_click=lambda _: self._select_mode("lan")),
            ft.TextButton(ft.Text("Bluetooth"), on_click=lambda _: self._select_mode("bluetooth")),
        ], spacing=2, expand=True, alignment="center")

    # ------------------------------------------------------------------ layout

    def build_layout(self, page: ft.Page):
        page.bgcolor = "#0B0F14"
        page.theme_mode = ft.ThemeMode.DARK
        page.padding = 0
        page.scroll = ft.ScrollMode.AUTO
        page.title = "Rig Phone"

        self.top_bar = ft.Container(
            content=ft.Column([
                ft.Row([ft.Text("RIG PHONE", size=22, weight=ft.FontWeight.BOLD, color="#F0F0F0"), self.status_dot],
                       alignment="spaceBetween"),
                self.status_text,
                self.mode_btns,
                ft.Row([self.host_field,
                        ft.TextButton(ft.Text("ПОДКЛЮЧИТЬСЯ"), on_click=lambda _: self._connect())],
                       spacing=8, alignment="center"),
            ], alignment="center", spacing=2, expand=True, padding=ft.Padding.all(16)),
            bgcolor="#0A0A0A",
        )
        self.main_area = ft.Column([
            ft.Text("ПРЕСЕТЫ", size=13, color="#888", padding=ft.Padding.only(left=12)),
            ft.Row([self.preset_search], spacing=8),
            self.preset_list,
            self.preset_status,
            self.ni_full_btn,
            ft.Divider(color="#262626"),
            ft.Text("СТОЙКА", size=13, color="#888"),
            self.modules_list,
            self.levels_text,
            ft.Row([self.bypass_switch, self.gate_switch, self.limiter_switch, self.test_tone_switch],
                   spacing=4, wrap=True),
            ft.Row([ft.Text("Вход:", size=12, color="#888"), self.input_mode_row], spacing=4),
            ft.Text("ПАРАМЕТРЫ", size=13, color="#888"),
            self.params_list,
            ft.Divider(color="#262626"),
            ft.Text("УПРАВЛЕНИЕ ПЛЕЕРОМ", size=13, color="#888"),
            self.player_buttons,
            ft.Row([self.record_switch, self.record_phone_switch], spacing=8, alignment="spaceBetween"),
            self.record_status,
            self.now_playing,
        ], spacing=4, expand=True)
        self.ping_stats = ft.Column([
            ft.Text("ПИНГ", size=13, color="#888"),
            self.ping_value,
            self.ping_bars,
        ])
        self.bottom_bar = ft.Container(
            content=ft.Column([
                ft.Divider(color="#262626"),
                self.ping_stats,
                ft.Divider(color="#262626"),
                ft.Text("МИНУСОВКИ", size=13, color="#888"),
                self.track_list,
            ]),
            padding=ft.Padding.all(16), bgcolor="#0A0A0A",
        )
        page.add(self.top_bar, self.main_area, self.bottom_bar)
        self._start_background_tasks()

    # ------------------------------------------------------------------ async

    def _start_background_tasks(self):
        self.running = True
        threading.Thread(target=self._ui_loop, daemon=True).start()
        threading.Thread(target=self._ping_loop, daemon=True).start()

    def _ui_loop(self):
        while self.running:
            try:
                self._apply_state(dict(self.client.state_cache))
                if self.page is not None:
                    self.page.update()
            except Exception:
                pass
            time.sleep(0.5)

    def _ping_loop(self):
        while self.running:
            try:
                r = self.client.ping()
            except Exception:
                r = {"error": True}
            self._update_ping(r)
            time.sleep(1.0)

    def _on_state_push(self, state: dict):
        """Callback из слушающего потока клиента: применяем push-состояние."""
        try:
            self._apply_state(state)
            if self.page is not None:
                self.page.update()
        except Exception:
            pass

    # ------------------------------------------------------------------ state -> UI

    def _apply_state(self, s: dict):
        if not s:
            return
        presets = s.get("presets") or []
        preset_obj = s.get("preset") or {}
        current_path = preset_obj.get("path", "") if isinstance(preset_obj, dict) else ""
        if current_path:
            self._current_preset_path = current_path
        sig = (len(presets), presets[0].get("name", "") if presets and isinstance(presets[0], dict) else "",
               current_path, self._search_text)
        if sig != self._preset_sig:
            self._preset_sig = sig
            self.presets = [p for p in presets if isinstance(p, dict)]
            self._rebuild_preset_list()

        modules = s.get("modules") or []
        msig = tuple((m.get("name", ""), m.get("bypass")) for m in modules if isinstance(m, dict))
        if msig != self._modules_sig:
            self._modules_sig = msig
            self.modules_list.controls = [
                ft.Text(f"{m.get('name', '?')}" + (" (bypass)" if m.get("bypass") else ""),
                        size=12, color="#CCC")
                for m in modules if isinstance(m, dict)
            ] or [ft.Text("Стойка пуста или не загружена", size=12, color="#888")]

        def db(v):
            try:
                return f"{float(v):.1f}"
            except Exception:
                return "--"

        self.levels_text.value = (
            f"IN {db(s.get('input_level_db'))} dB   OUT {db(s.get('output_level_db'))} dB   "
            f"CPU {db(s.get('cpu_percent'))}%")
        for switch, key in ((self.bypass_switch, "bypass"), (self.gate_switch, "gate"),
                            (self.limiter_switch, "limiter"), (self.test_tone_switch, "test_tone")):
            if key in s:
                switch.value = bool(s[key])
        mode = s.get("input_mode")
        if isinstance(mode, str) and mode and mode != self._input_mode:
            self._input_mode = mode
            self._rebuild_input_mode_row()

        tracks = (s.get("player") or {}).get("tracks", []) if isinstance(s.get("player"), dict) else []
        if tracks != self.tracks:
            self.tracks = tracks[:20]
            self._rebuild_tracks()

    def _rebuild_tracks(self):
        self.track_list.controls = [
            ft.Container(
                content=ft.ListTile(
                    title=ft.Text(t.get("name", ""), size=13, color="#AAA"),
                    leading=ft.Icon(I("HEADSET"), color="#18BC8C"),
                ),
                bgcolor="#111821", border_radius=8,
            )
            for t in self.tracks
        ]

    def _rebuild_preset_list(self):
        q = self._search_text.strip().lower()
        controls = []
        for p in self.presets:
            name = p.get("name", "")
            if q and q not in name.lower():
                continue
            is_current = p.get("path") == self._current_preset_path or p.get("current")
            controls.append(
                ft.Container(
                    content=ft.ListTile(
                        title=ft.Text(name, size=14, color="#18BC8C" if is_current else "#F0F0F0"),
                        leading=ft.Icon(I("ALBUM"), color="#18BC8C"),
                        on_click=lambda e, item=p: self._switch_preset(item.get("name", ""), item.get("path", "")),
                    ),
                    bgcolor="#16202B" if is_current else "#111821", border_radius=8,
                ))
        self.preset_list.controls = controls

    def _rebuild_params(self):
        params = [p for p in self.client.params_cache
                  if isinstance(p, dict) and 17 <= int(p.get("id", 0)) <= 260]
        sig = tuple((p.get("id"), round(float(p.get("value", 0.0)), 3)) for p in params)
        if sig == self._params_sig:
            return
        self._params_sig = sig
        controls = []
        for p in params:
            pid = int(p.get("id", 0))
            title = p.get("title", f"#{pid}")
            vstr = p.get("value_string", "")
            label = ft.Text(vstr, size=11, color="#AAA", width=90)
            slider = ft.Slider(
                min=0.0, max=1.0, value=float(p.get("value", 0.0)), expand=True,
                on_change=lambda e, pid=pid, lbl=label: self._param_changed(pid, e.control.value, lbl),
                on_change_end=lambda e, pid=pid, lbl=label: self._param_released(pid, e.control.value, lbl),
            )
            controls.append(ft.Row([
                ft.Text(title, size=11, color="#CCC", width=170),
                slider,
                label,
            ], spacing=4))
        self.params_list.controls = controls or [ft.Text("Параметры не загружены", size=12, color="#888")]

    def _rebuild_input_mode_row(self):
        self.input_mode_row.controls = [
            ft.TextButton(
                ft.Text(m, color="#18BC8C" if m == self._input_mode else "#888"),
                on_click=lambda _: self._set_input_mode(m))
            for m in ("L", "Stereo", "R")
        ]

    # ------------------------------------------------------------------ UI update

    def _update_ping(self, r: dict):
        if isinstance(r, dict) and r.get("rtt_ms"):
            ms = r["rtt_ms"]
            self.ping_value.value = f"{ms:.1f} мс"
            good, bad = "#18BC8C", "#D4767A"
            n = min(20, max(1, int(ms / 5)))
            self.ping_bars.controls = [
                ft.Container(width=3, height=14, color=good if ms < 60 else bad) for _ in range(n)
            ]
        else:
            self.ping_value.value = "--"
            self.ping_bars.controls = []

    # ------------------------------------------------------------------ handlers

    def _set_status(self, text: str, color: str):
        self.status_dot.bgcolor = color
        self.status_text.value = text

    def _safe_update(self):
        try:
            if self.page is not None:
                self.page.update()
        except Exception:
            pass

    def _connect(self):
        host = (self.host_field.value or "127.0.0.1").strip() or "127.0.0.1"
        mode = self.mode

        def worker():
            try:
                self.client.disconnect()
            except Exception:
                pass
            self.client.host = host
            self.client.mode = mode
            r = self.client.connect()
            if r.get("status") == "connected":
                self._set_status(f"Connected ({mode} {host})", "#18BC8C")
                # Полный список пресетов и параметры — в фоне, без блокировки UI.
                self.client.list_presets()
                self.client.list_params()
                self._apply_state(dict(self.client.state_cache))
                self._rebuild_params()
            else:
                self._set_status(f"Connection failed: {r.get('message', 'unknown')}", "#D4767A")
            self._safe_update()

        threading.Thread(target=worker, daemon=True).start()

    def _select_mode(self, mode: str):
        self.mode = mode
        self.client.mode = mode
        self._connect()

    def _on_search_changed(self, value: str):
        self._search_text = value
        self._preset_sig = None
        self._rebuild_preset_list()
        self._safe_update()

    def _switch_preset(self, name: str, path: str = ""):
        self.now_playing.value = "Preset: " + name
        self.preset_status.value = f"Загрузка {name}..."
        self._safe_update()
        threading.Thread(target=self._load_preset_worker, args=(name, path), daemon=True).start()

    def _load_preset_worker(self, name: str, path: str):
        value = self.client.load_preset(path=path or None, name=name or None)
        if value is None:
            self.preset_status.value = f"{name}: нет ответа от хоста"
            self.ni_full_btn.visible = False
        elif value.get("needs_capture"):
            self.preset_status.value = (f"{name}: кэша нет (needs_capture) — "
                                        "загрузите стойку через NI Full")
            self.ni_full_btn.visible = True
        elif value.get("assembled"):
            self.preset_status.value = f"{name}: загружен (assembled из .ngrr)"
            self.ni_full_btn.visible = False
        elif value.get("cached"):
            self.preset_status.value = f"{name}: загружен из кэша .vst3state"
            self.ni_full_btn.visible = False
        else:
            self.preset_status.value = f"{name}: loaded={value.get('loaded')}"
            self.ni_full_btn.visible = False
        self._rebuild_params()
        self._safe_update()

    def _request_ni_full(self):
        self.client.set_toggle("ni_full", True)
        self.preset_status.value = ("NI Full открыт: кликните пресет в браузере NI — "
                                    "он закэшируется и вернётся в Rack")
        self._safe_update()

    def _param_changed(self, param_id: int, value: float, label):
        self.client.param_set(param_id, float(value))  # троттлинг 40 мс внутри клиента
        label.value = f"{float(value):.3f}"

    def _param_released(self, param_id: int, value: float, label):
        def worker():
            self.client.param_set_final(param_id, float(value))

            def refresh():
                got = self.client.get_param(param_id)
                if got is not None and got.get("value_string"):
                    label.value = got["value_string"]
                self._safe_update()

            threading.Thread(target=refresh, daemon=True).start()

        threading.Thread(target=worker, daemon=True).start()

    def _set_input_mode(self, mode: str):
        self._input_mode = mode
        self._rebuild_input_mode_row()
        self.client.set_toggle("input_mode", value=mode)
        self._safe_update()

    def _toggle_recording(self):
        if not self.is_recording:
            self.client.record_start()
            self.is_recording = True
            self.record_status.value = "Recording started on PC"
        else:
            self.client.record_stop()
            self.is_recording = False
            self.record_status.value = "Recording stopped"

    def _toggle_phone_record(self):
        if self._phone_recording_on:
            st = self.client.stop_local_record()
            self.record_status.value = f"Phone recording stopped ({st.get('path')})"
        else:
            st = self.client.start_local_record()
            self.record_status.value = f"Phone recording started ({st.get('path')})"
        self._phone_recording_on = not self._phone_recording_on

    def _play(self):
        self.client.play()
        self.client.status_player()
        self.now_playing.value = "Playing on PC"

    def _pause(self):
        self.client.pause()
        self.now_playing.value = "Paused"

    def _next(self):
        self.client.next()
        self.now_playing.value = "Next track"

    def _prev(self):
        self.client.previous()
        self.now_playing.value = "Previous track"

    def _populate(self):
        self._rebuild_preset_list()
        self._rebuild_tracks()

    def on_page_start(self, page: ft.Page):
        self.page = page
        self.build_layout(page)
        self._connect()
        self._populate()
        page.update()


def main():
    ft.app(target=PhoneApp().on_page_start)
