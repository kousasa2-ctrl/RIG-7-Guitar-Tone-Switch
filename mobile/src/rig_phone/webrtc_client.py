"""Rig-phone — WebRTC-клиент (aiortc), альтернативная архитектура для Internet-режима.

Устройство:
- RTCPeerConnection гитариста: addTrack(GuitarPhoneTrack) + создание offer.
- Подписываемся на answer через Node-сигнальный сервер и применяем.
- ICE: manual pump — опрашиваем getLocalCandidates() и добавляем удалённые через addIceCandidate.
- Входящий track = обработанный гитарный звук, читаем через track.recv() (RemoteStreamTrack.queue).

Это честный WebRTC-путь: на андроиде нативный WebRTC можно портировать по тем же протоколам
(PeerJS-совместимый сигнализация и обмен ICE-кандидатами).
"""
from __future__ import annotations

import asyncio
import json
import threading
from typing import Any, Callable

from aiortc import RTCConfiguration, RTCPeerConnection, RTCSessionDescription
from aiortc.mediastreams import AudioFrame, MediaStreamTrack
from aiortc.rtcicetransport import RTCIceCandidate

import numpy as np


def _apply_opus_params(desc: RTCSessionDescription) -> RTCSessionDescription:
    """ADR-16: opus/Opus params for guitar stream:
    stereo=1; maxaveragebitrate=510000; usedtx=0; useinbandfec=1.
    Applied to the offer SDP's opus fmtp line."""
    import re

    sdp = desc.sdp
    opus_pts = set(m.group(1) for m in re.finditer(r"a=rtpmap:(\d+) opus/", sdp))
    if not opus_pts:
        return desc

    params = "stereo=1;maxaveragebitrate=510000;usedtx=0;useinbandfec=1"

    def _repl(m: "re.Match[str]") -> str:
        pt = m.group(1)
        if pt in opus_pts:
            return f"a=fmtp:{pt} {params}"
        return m.group(0)

    new_sdp = re.sub(r"a=fmtp:(\d+)[^\r\n]*", _repl, sdp)
    if new_sdp == sdp:
        return desc
    return RTCSessionDescription(new_sdp, desc.type)


class GuitarPhoneTrack(MediaStreamTrack):
    """Phone-side track: produces guitar PCM frames on demand."""

    kind = "audio"

    def __init__(self, sample_rate: int = 48000):
        super().__init__()
        self.sample_rate = sample_rate
        self._pcm_bytearray = bytearray()
        self._event = asyncio.Event()
        self.written = 0

    def write_pcm(self, pcm: bytes) -> None:
        """Записываем частичный гитарный PCM (для простых тестов и валидации)."""
        if not pcm:
            return
        self._pcm_bytearray.extend(pcm)
        self.written += len(pcm)
        self._event.set()

    async def recv(self):
        while True:
            if self._pcm_bytearray:
                pcm = bytes(self._pcm_bytearray[:1920])
                del self._pcm_bytearray[:1920]
                arr = np.frombuffer(pcm, dtype=np.int16).astype(np.float32) / 32768.0
                return AudioFrame.from_ndarray(arr.reshape(-1, 1), layout="mono", sample_rate=self.sample_rate)
            self._event.clear()
            try:
                await asyncio.wait_for(self._event.wait(), timeout=0.5)
            except asyncio.TimeoutError:
                pass


def get_ice_transports(pc: RTCPeerConnection):
    return list(pc._RTCPeerConnection__iceTransports)


def get_local_candidates(pc: RTCPeerConnection):
    cands = []
    for t in get_ice_transports(pc):
        cands.extend(t.iceGatherer.getLocalCandidates())
    return cands


def candidate_to_dict(cand: RTCIceCandidate) -> dict | None:
    """Сериализация aiortc RTCIceCandidate -> словарь для передачи через сигнальный сервер."""
    return {
        "component": cand.component,
        "foundation": cand.foundation,
        "ip": cand.ip,
        "port": cand.port,
        "priority": cand.priority,
        "protocol": cand.protocol,
        "type": cand.type,
        "relatedAddress": cand.relatedAddress,
        "relatedPort": cand.relatedPort,
        "sdpMid": cand.sdpMid,
        "sdpMLineIndex": cand.sdpMLineIndex,
        "tcpType": cand.tcpType,
    }


def candidate_from_dict(d: dict | None) -> RTCIceCandidate | None:
    if not d:
        return None
    return RTCIceCandidate(
        component=d.get("component", 1),
        foundation=d.get("foundation", ""),
        ip=d.get("ip"),
        port=d.get("port", 0),
        priority=d.get("priority", 0),
        protocol=d.get("protocol", "udp"),
        type=d.get("type", "host"),
        relatedAddress=d.get("relatedAddress"),
        relatedPort=d.get("relatedPort"),
        sdpMid=d.get("sdpMid"),
        sdpMLineIndex=d.get("sdpMLineIndex"),
        tcpType=d.get("tcpType"),
    )


class PhoneWebRTCClient:
    """aiortc-клиент: PhoneClient-совместимый интерфейс для Internet-режима (реальный WebRTC)."""

    def __init__(self, signaling_url: str, phone_id: str = "phone-webrtc-1", mode: str = "internet"):
        self.signaling_url = signaling_url
        self.phone_id = phone_id
        self.mode = mode
        self.pc: RTCPeerConnection | None = None
        self.track: GuitarPhoneTrack | None = None
        self.on_audio_chunk: Callable[[bytes], None] | None = None
        self._loop: asyncio.AbstractEventLoop | None = None
        self._thread: threading.Thread | None = None
        self.connected = False
        self.ping_rtt_ms: float | None = None
        self.guitar_out_bytes = 0
        self.state_cache: dict[str, Any] = {"mode": "internet", "connected": False}
        self._loop_ready = threading.Event()

    # ------------------------------------------------------------------ run loop
    def start(self):
        self._thread = threading.Thread(target=self._run, daemon=True, name="rig_phone_webrtc")
        self._thread.start()

    def _run(self):
        loop = asyncio.new_event_loop()
        asyncio.set_event_loop(loop)
        self._loop = loop
        self._loop_ready.set()
        loop.run_until_complete(self._main())

    def run_coro(self, coro, timeout=15.0):
        self._loop_ready.wait()
        return asyncio.run_coroutine_threadsafe(coro, self._loop).result(timeout)

    # ------------------------------------------------------------------ WebRTC flow
    async def _main(self):
        import websockets.asyncio.client as wsclient

        ws = await wsclient.connect(f"{self.signaling_url}?client={self.phone_id}")
        self.pc = pc = RTCPeerConnection()
        self.track = GuitarPhoneTrack()
        pc.addTrack(self.track)

        async def on_track(track):
            if track.kind == "audio":
                async def read_loop():
                    while True:
                        try:
                            frame = await track.recv()
                        except Exception:
                            break
                        if frame is None:
                            break
                        try:
                            self.guitar_out_bytes += len(frame.to_ndarray())
                            if self.on_audio_chunk:
                                self.on_audio_chunk(frame.to_ndarray().tobytes())
                        except Exception:
                            pass
                asyncio.ensure_future(read_loop())

        @pc.on("track")
        async def _track(track):
            await on_track(track)

        @pc.on("icecandidate")
        async def _ice(candidate):
            if candidate is not None:
                await ws.send(json.dumps({
                    "type": "ice", "from": self.phone_id, "to": "pc-host",
                    "id": self.phone_id, "candidate": candidate_to_dict(candidate),
                }))

        @pc.on("connectionstatechange")
        async def _state():
            self.connected = pc.connectionState == "connected"
            self.state_cache["connected"] = self.connected

        offer = await pc.createOffer()
        offer = _apply_opus_params(offer)
        await pc.setLocalDescription(offer)
        await ws.send(json.dumps({
            "type": "offer", "from": self.phone_id, "to": "pc-host",
            "id": self.phone_id, "sdp": pc.localDescription.sdp,
        }))

        while True:
            try:
                raw = await ws.recv()
            except Exception:
                break
            msg = json.loads(raw)
            t = msg.get("type")
            if t == "answer" and msg.get("to") == self.phone_id:
                await pc.setRemoteDescription(RTCSessionDescription(msg["sdp"], "answer"))
            elif t == "ice" and msg.get("to") == self.phone_id:
                for tp in get_ice_transports(pc):
                    await tp.addRemoteCandidate(candidate_from_dict(msg.get("candidate")))
            # manual ICE pump
            for cand in get_local_candidates(pc):
                await ws.send(json.dumps({
                    "type": "ice", "from": self.phone_id, "to": "pc-host",
                    "id": self.phone_id, "candidate": candidate_to_dict(cand),
                }))
            if self.connected:
                await asyncio.sleep(0.05)

    def send_guitar_pcm(self, pcm: bytes) -> None:
        if self.track:
            self.track.write_pcm(pcm)

    def wait_connected(self, timeout: float = 20.0) -> bool:
        import time
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.connected:
                return True
            time.sleep(0.1)
        return False

    def stats(self) -> dict:
        return {
            "mode": self.mode,
            "connected": self.connected,
            "guitar_out_bytes": self.guitar_out_bytes,
            "ping_rtt_ms": self.ping_rtt_ms,
        }
