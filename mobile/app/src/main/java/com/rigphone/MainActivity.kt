package com.rigphone

import android.Manifest
import android.content.pm.PackageManager
import android.media.*
import android.os.Bundle
import android.util.Base64
import android.view.WindowManager
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import javax.net.SocketFactory
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.*
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke as DrawStroke
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChange
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rigphone.protocol.*
import com.google.gson.JsonObject
import com.rigphone.ui.theme.*
import com.rigphone.util.RigLog
import com.rigphone.net.RigBtClient
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import okhttp3.*
import okio.ByteString
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.*

private val tunerUiFlow = kotlinx.coroutines.flow.MutableStateFlow(TunerState())

class MainActivity : ComponentActivity() {
    private val audioPerm = registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
        RigLog.i("RECORD_AUDIO permission result granted=")
    }
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        RigLog.init(applicationContext)
        val autoTest = intent?.getStringExtra("auto_test") == "1" || intent?.getBooleanExtra("auto_test", false) == true
        val autoBt = intent?.getStringExtra("auto_bt") == "1" || intent?.getBooleanExtra("auto_bt", false) == true
        val testCmd = intent?.getStringExtra("test_cmd") ?: ""
        RigClient.AUTO_TEST = autoTest
        RigBtClient.AUTO_BT = autoBt
        RigClient.TEST_CMD = testCmd
        RigLog.i("MainActivity.onCreate pkg= device=  sdk= autoTest= autoBt= testCmd=")
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            try { audioPerm.launch(Manifest.permission.RECORD_AUDIO) } catch (_: Throwable) {}
        }
        logLanDiscovery()
        try {
            val btClient = RigBtClient(applicationContext)
            btClient.logPairedDevices()
            RigLog.i("BT: client ready (RFCOMM SPP UUID=)")
        } catch (t: Throwable) {
            RigLog.e("BT: readiness check failed: ", t)
        }
        setContent { RigPhoneTheme { RigApp() } }
    }

    private fun logLanDiscovery() {
        RigLog.i("LAN discovery: starting NSD/mDNS probe + UDP broadcast (best-effort, no hardcoded target IP)")
        try {
            val nsd = getSystemService(android.content.Context.NSD_SERVICE) as? android.net.nsd.NsdManager
            if (nsd == null) { RigLog.w("LAN discovery: NsdManager unavailable"); return }
            val listener = object : android.net.nsd.NsdManager.DiscoveryListener {
                override fun onDiscoveryStarted(regType: String) { RigLog.i("NSD discovery started type=") }
                override fun onServiceFound(service: android.net.nsd.NsdServiceInfo) { RigLog.i("NSD service found name= type=") }
                override fun onServiceLost(service: android.net.nsd.NsdServiceInfo) { RigLog.w("NSD service lost name=") }
                override fun onDiscoveryStopped(serviceType: String) { RigLog.i("NSD discovery stopped type=") }
                override fun onStartDiscoveryFailed(serviceType: String, errorCode: Int) { RigLog.w("NSD start failed type= err=") }
                override fun onStopDiscoveryFailed(serviceType: String, errorCode: Int) { RigLog.w("NSD stop failed type= err=") }
            }
            nsd.discoverServices("_http._tcp.", android.net.nsd.NsdManager.PROTOCOL_DNS_SD, listener)
            window.decorView.postDelayed({
                try { nsd.stopServiceDiscovery(listener); RigLog.i("NSD discovery stop requested") } catch (t: Throwable) { RigLog.w("NSD stop error: ") }
            }, 5000)
        } catch (t: Throwable) { RigLog.e("LAN discovery NSD error: ", t) }
        Thread({
            try {
                val sock = java.net.DatagramSocket()
                sock.soTimeout = 1000
                val msg = "RIGPHONE_DISCOVER_V1".toByteArray()
                // Broadcast to 255.255.255.255 — нет зашитого домашнего IP.
                val pkt = java.net.DatagramPacket(msg, msg.size, java.net.InetAddress.getByName("255.255.255.255"), 8073)
                sock.send(pkt)
                RigLog.i("UDP discovery probe sent to 255.255.255.255:8073 bytes= (best-effort)")
                sock.close()
            } catch (t: Throwable) { RigLog.w("UDP discovery probe failed: ", t) }
        }, "rig-udp-discovery").start()
    }
}

enum class ScreenMode(val title: String) {
    RACK("Стойка пресета"),
    AUDIO("Настройки звука и Аудиомост"),
    PLUGINS("Настройки плагинов и Подключения"),
    VGUITAR("Виртуальная гитара (Гриф)"),
    TUNER("Тюнер и Метроном")
}
class RigClient(private val appContext: android.content.Context) {
    companion object { @Volatile var AUTO_TEST: Boolean = false; @Volatile var TEST_CMD: String = "" }
    private var client: OkHttpClient = buildClient(null)
    @Volatile private var boundWifiNetwork: Network? = null
    private var ws: WebSocket? = null
    private var audioWs: WebSocket? = null
    @Volatile private var host: String = ""
    @Volatile private var port: Int = 8071
    @Volatile private var manualClose: Boolean = false
    @Volatile private var reconnecting: Boolean = false
    var onState: ((EngineState) -> Unit)? = null
    var onConnected: ((Boolean) -> Unit)? = null
    var onLog: ((String) -> Unit)? = null
    var onParams: ((List<ParamItem>) -> Unit)? = null
    var onAudioFrame: ((ByteArray) -> Unit)? = null
    @Volatile var lastPingRttMs: Double = 0.0

    private val audioFrames = AtomicLong(0)
    private val audioBytes = AtomicLong(0)
    @Volatile private var audioLastLogMs: Long = 0L
    private val testRan = AtomicBoolean(false)
    @Volatile private var lastPresetList: List<PresetItem> = emptyList()
    @Volatile private var lastParams: List<ParamItem> = emptyList()
    @Volatile private var lastPresets: List<PresetItem> = emptyList()
    @Volatile private var lastModules: List<ModuleItem> = emptyList()
    @Volatile private var lastPresetName: String = ""
    private val presetAccum = LinkedHashMap<String, PresetItem>()
    private val requestedPresetOffsets = mutableSetOf<Int>()

    private fun isLocalLanHost(host: String): Boolean {
        val h = host.trim().lowercase()
        if (h.endsWith(".local")) return true
        val parts = h.split(".")
        if (parts.size == 4 && parts.all { it.toIntOrNull() != null }) {
            val a = parts[0].toInt(); val b = parts[1].toInt()
            if (a == 10) return true
            if (a == 192 && b == 168) return true
            if (a == 172 && b in 16..31) return true
            if (a == 169 && b == 254) return true
            if (a == 127) return true
        }
        return false
    }

    private fun findWifiNetwork(): Network? {
        return try {
            val cm = appContext.getSystemService(android.content.Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return null
            for (n in cm.allNetworks) {
                val caps = cm.getNetworkCapabilities(n) ?: continue
                if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) {
                    val lp = try { cm.getLinkProperties(n) } catch (_: Throwable) { null }
                    val addrs = try { lp?.linkAddresses?.joinToString(",") { it.address.hostAddress ?: "?" } } catch (_: Throwable) { "?" }
                    RigLog.i("NET: found TRANSPORT_WIFI network=$n if=${lp?.interfaceName} addrs=$addrs")
                    return n
                }
            }
            RigLog.w("NET: no TRANSPORT_WIFI network found (all=${cm.allNetworks.size})")
            null
        } catch (t: Throwable) { RigLog.w("NET: wifi network lookup failed: ${t.message}", t); null }
    }

    private fun buildClient(socketFactory: SocketFactory?): OkHttpClient {
        val b = OkHttpClient.Builder()
            .readTimeout(0, TimeUnit.MILLISECONDS)
            .writeTimeout(0, TimeUnit.MILLISECONDS)
            .pingInterval(10, TimeUnit.SECONDS)
            .connectTimeout(5, TimeUnit.SECONDS)
        if (socketFactory != null) b.socketFactory(socketFactory)
        return b.build()
    }

    private fun prepareNetworkForHost(host: String) {
        boundWifiNetwork = null
        if (isLocalLanHost(host)) {
            val wifi = findWifiNetwork()
            if (wifi != null) {
                boundWifiNetwork = wifi
                client = buildClient(wifi.socketFactory)
                RigLog.i("NET: sockets bound to WIFI network for LAN host=$host network=$wifi")
            } else {
                client = buildClient(null)
                RigLog.w("NET: LAN host=$host but no WIFI network; using default network")
            }
        } else {
            client = buildClient(null)
            RigLog.i("NET: non-LAN host=$host; using default network")
        }
    }

    fun connect(host: String, port: Int = 8071) {
        manualClose = false
        this.host = host; this.port = port
        prepareNetworkForHost(host)
        val bound = if (boundWifiNetwork != null) "WIFI" else "default"
        RigLog.i("connect: host=$host controlPort=$port audioPort=${port + 1} pingPort=${port + 2} boundTo=$bound")
        onLog?.invoke("connect $host:$port ($bound)")
        probeTcpPing(host, port + 2)
        connectControl(host, port)
        connectAudio(host, port + 1)
    }

    private fun scheduleReconnect(reason: String) {
        if (manualClose) { RigLog.i("WS reconnect skipped (manual close): $reason"); return }
        if (host.isBlank()) return
        if (reconnecting) return
        reconnecting = true
        RigLog.w("WS reconnect scheduled in 1500ms reason=$reason host=$host:$port")
        Thread({
            try { Thread.sleep(1500) } catch (_: Throwable) {}
            reconnecting = false
            if (manualClose) { RigLog.i("WS reconnect aborted (manual close)"); return@Thread }
            RigLog.i("WS reconnecting now host=$host:$port")
            connect(host, port)
        }, "rig-ws-reconnect").start()
    }

    private fun connectControl(host: String, port: Int) {
        val url = "ws://$host:$port/ws/control?client_id=android-rigphone"
        RigLog.i("WS control connecting url=$url boundTo=${if (boundWifiNetwork != null) "WIFI" else "default"}")
        val req = Request.Builder().url(url).build()
        ws = client.newWebSocket(req, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                RigLog.i("WS control OPEN code=${response.code} msg=${response.message} boundTo=${if (boundWifiNetwork != null) "WIFI" else "default"}")
                onConnected?.invoke(true)
            }
            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                RigLog.e("WS control FAILURE respCode=${response?.code} respMsg=${response?.message} err=${t.message}", t)
                onConnected?.invoke(false)
                scheduleReconnect("control failure: ${t.message}")
            }
            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                RigLog.i("WS control CLOSED code=$code reason=$reason")
                onConnected?.invoke(false)
                scheduleReconnect("control closed code=$code")
            }
            override fun onClosing(webSocket: WebSocket, code: Int, reason: String) { RigLog.i("WS control CLOSING code=$code reason=$reason") }
            override fun onMessage(webSocket: WebSocket, text: String) { handleControl(decodeControlText(text), "text") }
            override fun onMessage(webSocket: WebSocket, bytes: ByteString) { handleControl(decodeControlBytes(bytes), "binary(${bytes.size})") }
        })
    }

    private fun connectAudio(host: String, port: Int) {
        val url = "ws://$host:$port/ws/audio?client_id=android-rigphone"
        RigLog.i("WS audio connecting url=$url boundTo=${if (boundWifiNetwork != null) "WIFI" else "default"}")
        val req = Request.Builder().url(url).build()
        audioWs = client.newWebSocket(req, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) { RigLog.i("WS audio OPEN code=${response.code} boundTo=${if (boundWifiNetwork != null) "WIFI" else "default"}") }
            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) { RigLog.w("WS audio FAILURE respCode=${response?.code} err=${t.message}", t) }
            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) { flushAudioStats(true); RigLog.i("WS audio CLOSED code=$code reason=$reason") }
            override fun onMessage(webSocket: WebSocket, text: String) {
                noteAudioFrame(text.length.toLong())
                decodeAudioJson(text)?.let { onAudioFrame?.invoke(it) }
            }
            override fun onMessage(webSocket: WebSocket, bytes: ByteString) {
                noteAudioFrame(bytes.size.toLong())
                try {
                    val pcm = decodeAudioBytes(bytes.toByteArray())
                    if (pcm != null) onAudioFrame?.invoke(pcm)
                } catch (t: Throwable) { RigLog.w("Audio RX decode failed: ${t.message}") }
            }
        })
    }

    fun sendAudioPcm(bytes: ByteArray, channels: Int = 1, sampleRate: Int = 48000): Boolean {
        return try {
            val b64 = Base64.encodeToString(bytes, Base64.NO_WRAP)
            val json = """{"type":"audio","ts":0,"data":{"channels":$channels,"sampleRate":$sampleRate,"pcm":"$b64"}}"""
            val frame = rg01PackBytes(json.toByteArray(Charsets.UTF_8))
            audioWs?.send(ByteString.of(*frame)) ?: false
        } catch (t: Throwable) {
            RigLog.w("Audio TX encode/send failed: ${t.message}"); false
        }
    }

    private fun rg01PackBytes(payload: ByteArray): ByteArray {
        val out = ByteArray(8 + payload.size)
        out[0] = 'R'.code.toByte(); out[1] = 'G'.code.toByte(); out[2] = '0'.code.toByte(); out[3] = '1'.code.toByte()
        val n = payload.size
        out[4] = (n and 0xFF).toByte(); out[5] = ((n shr 8) and 0xFF).toByte(); out[6] = ((n shr 16) and 0xFF).toByte(); out[7] = ((n shr 24) and 0xFF).toByte()
        System.arraycopy(payload, 0, out, 8, payload.size)
        return out
    }

    private fun noteAudioFrame(bytes: Long) {
        val n = audioFrames.incrementAndGet()
        val b = audioBytes.addAndGet(bytes)
        val now = System.currentTimeMillis()
        if (audioLastLogMs == 0L) audioLastLogMs = now
        if (now - audioLastLogMs >= 3000L) {
            audioLastLogMs = now
            RigLog.i("WS audio RX summary: frames=$n bytes=$b lastFrameBytes=$bytes")
        } else if (n == 1L) {
            RigLog.i("WS audio RX first frame bytes=$bytes")
        }
    }

    private fun flushAudioStats(force: Boolean) {
        val n = audioFrames.get(); val b = audioBytes.get()
        if (force || n > 0) RigLog.i("WS audio RX total: frames=$n bytes=$b")
    }

    private fun decodeAudioBytes(arr: ByteArray): ByteArray? {
        val json = if (arr.size >= 8 && arr[0] == 'R'.code.toByte() && arr[1] == 'G'.code.toByte() && arr[2] == '0'.code.toByte() && arr[3] == '1'.code.toByte()) {
            val payloadLen = arr.size - 8
            String(arr, 8, payloadLen.coerceAtLeast(0), Charsets.UTF_8)
        } else {
            val s = String(arr, Charsets.UTF_8)
            if (s.trimStart().startsWith("{")) s else return arr
        }
        return decodeAudioJson(json)
    }

    private fun decodeAudioJson(json: String): ByteArray? {
        return try {
            val obj = RigProtocol.parse(json) ?: return null
            if (obj.get("type")?.asString != "audio") return null
            val data = obj.getAsJsonObject("data") ?: return null
            val b64 = data.get("pcm")?.asString ?: return null
            Base64.decode(b64, Base64.DEFAULT)
        } catch (_: Throwable) { null }
    }

    private fun decodeControlBytes(bytes: ByteString): String {
        val arr = bytes.toByteArray()
        if (arr.size >= 8 && arr[0] == 'R'.code.toByte() && arr[1] == 'G'.code.toByte() && arr[2] == '0'.code.toByte() && arr[3] == '1'.code.toByte()) {
            val le = ((arr[4].toInt() and 0xFF)) or ((arr[5].toInt() and 0xFF) shl 8) or ((arr[6].toInt() and 0xFF) shl 16) or ((arr[7].toInt() and 0xFF) shl 24)
            val be = ((arr[7].toInt() and 0xFF)) or ((arr[6].toInt() and 0xFF) shl 8) or ((arr[5].toInt() and 0xFF) shl 16) or ((arr[4].toInt() and 0xFF) shl 24)
            val payloadLen = arr.size - 8
            val useLen = when { le == payloadLen -> le; be == payloadLen -> be; else -> payloadLen }
            val start = 8
            val end = (start + useLen).coerceAtMost(arr.size)
            return String(arr, start, end - start, Charsets.UTF_8).trimStart('\u0000', ' ', '\n', '\r', '\t')
        }
        return bytes.utf8().trimStart('\u0000')
    }

    private fun decodeControlText(text: String): String {
        if (text.startsWith("RG01") && text.length > 8) {
            val candidate = text.substring(8).trimStart('\u0000', ' ', '\n', '\r', '\t')
            if (candidate.startsWith("{") || candidate.startsWith("[")) return candidate
        }
        return text
    }

    private fun probeTcpPing(host: String, port: Int) {
        Thread({
            try {
                val t0 = System.currentTimeMillis()
                val sock = try {
                    boundWifiNetwork?.socketFactory?.createSocket() ?: Socket()
                } catch (_: Throwable) { Socket() }
                RigLog.i("TCP ping socket created boundTo=${if (boundWifiNetwork != null) "WIFI" else "default"} host=$host port=$port")
                sock.use { s ->
                    s.connect(InetSocketAddress(host, port), 2000)
                    val ms = System.currentTimeMillis() - t0
                    val local = try { s.localSocketAddress?.toString() ?: "?" } catch (_: Throwable) { "?" }
                    lastPingRttMs = ms.toDouble()
                    RigLog.i("TCP ping OK host=$host port=$port connectMs=$ms local=$local boundTo=${if (boundWifiNetwork != null) "WIFI" else "default"}")
                    try {
                        s.getOutputStream().write("ping\n".toByteArray())
                        s.getOutputStream().flush()
                        val buf = ByteArray(256)
                        s.soTimeout = 1500
                        val n = try { s.getInputStream().read(buf) } catch (t: Throwable) { RigLog.w("TCP ping read timeout/err port=$port err=${t.message}"); -1 }
                        val reply = if (n > 0) String(buf, 0, n).trim() else "<no-reply>"
                        lastPingRttMs = ms.toDouble()
                        RigLog.i("TCP ping reply port=$port bytes=$n reply=$reply rttMs~=$ms")
                    } catch (t: Throwable) { RigLog.w("TCP ping write/read failed port=$port err=${t.message}", t) }
                }
            } catch (t: Throwable) { RigLog.w("TCP ping FAILED host=$host port=$port err=${t.message}", t) }
        }, "rig-tcp-ping").start()
    }

    fun close() {
        manualClose = true
        RigLog.i("close(): closing sockets host=$host")
        try { ws?.close(1000, "bye") } catch (_: Throwable) {}
        try { audioWs?.close(1000, "bye") } catch (_: Throwable) {}
        flushAudioStats(force = true)
        ws = null; audioWs = null
    }

    fun send(json: String) {
        try {
            val ok = ws?.send(json) ?: false
            if (!ok) RigLog.w("TX control send returned false/closed op=${extractOp(json)}")
            else RigLog.d("TX control op=${extractOp(json)} len=${json.length}")
        } catch (t: Throwable) { RigLog.e("TX control failed op=${extractOp(json)} err=${t.message}", t) }
    }

    private fun extractOp(json: String): String = try { RigProtocol.parse(json)?.get("op")?.asString ?: "?" } catch (_: Throwable) { "?" }

    private fun maybeRunIntegrationTest() {
        if (TEST_CMD == "metro_toggle") {
            if (!testRan.compareAndSet(false, true)) return
            Thread({
                try {
                    Thread.sleep(2000)
                    RigLog.i("TEST_CMD: metronome.set enabled=true bpm=120")
                    send(RigProtocol.metronomeSet(enabled = true, bpm = 120, beatsPerBar = 4, volume = 0.5f))
                    Thread.sleep(1000)
                    RigLog.i("TEST_CMD: metronome.tap")
                    send(RigProtocol.metronomeTap())
                    Thread.sleep(1000)
                    RigLog.i("TEST_CMD: metronome.set enabled=false")
                    send(RigProtocol.metronomeSet(enabled = false))
                    RigLog.i("TEST_CMD: metro_toggle done")
                } catch (t: Throwable) { RigLog.e("TEST_CMD metro_toggle error: ${t.message}", t) }
            }, "rig-testcmd").start()
            return
        }
        if (TEST_CMD == "vguitar_note") {
            if (!testRan.compareAndSet(false, true)) return
            Thread({
                try {
                    Thread.sleep(2000)
                    RigLog.i("TEST_CMD: vguitar.note_on str=0 fret=0 midi=64")
                    send(RigProtocol.vguitarNoteOn(0, 0, 64, 0.85f))
                    Thread.sleep(500)
                    RigLog.i("TEST_CMD: vguitar.note_off str=0")
                    send(RigProtocol.vguitarNoteOff(0))
                    Thread.sleep(300)
                    RigLog.i("TEST_CMD: vguitar.all_off")
                    send(RigProtocol.vguitarAllOff())
                    RigLog.i("TEST_CMD: vguitar_note done")
                } catch (t: Throwable) { RigLog.e("TEST_CMD vguitar_note error: ${t.message}", t) }
            }, "rig-testcmd").start()
            return
        }
        if (!AUTO_TEST) return
        if (!testRan.compareAndSet(false, true)) return
        Thread({
            try {
                var waitMs = 0
                while (waitMs < 20000 && (lastPresetList.isEmpty() || lastParams.isEmpty())) { Thread.sleep(500); waitMs += 500 }
                RigLog.i("TEST: starting integration test sequence presets=${lastPresetList.size} params=${lastParams.size} waitedMs=$waitMs")
                try {
                    val pcm = ByteArray(1024) { i -> ((i * 13) and 0x7F).toByte() }
                    val ok = audioWs?.send(ByteString.of(*pcm)) ?: false
                    RigLog.i("TEST: audio frame sent to 8072 bytes=${pcm.size} ok=$ok")
                } catch (t: Throwable) { RigLog.e("TEST: audio frame send failed: ${t.message}", t) }
                val target = lastPresetList.firstOrNull { !it.current } ?: lastPresetList.firstOrNull()
                if (target != null) { RigLog.i("TEST: preset.load -> '${target.name}' path='${target.path}'"); send(RigProtocol.presetLoad(target.path)) }
                Thread.sleep(1500); send(RigProtocol.engineState()); Thread.sleep(500)
                val p = lastParams.firstOrNull()
                if (p != null) { val newVal = if (p.value > 0.5) 0.25 else 0.75; RigLog.i("TEST: param.set id=${p.id} title='${p.title}' old=${p.value} new=$newVal"); send(RigProtocol.paramSet(p.id, newVal)) }
                Thread.sleep(1000); send(RigProtocol.engineState()); Thread.sleep(1500)
                RigLog.i("TEST: requesting final engine.state for confirmation"); send(RigProtocol.engineState()); RigLog.i("TEST: sequence finished")
            } catch (t: Throwable) { RigLog.e("TEST: sequence error: ${t.message}", t) }
        }, "rig-test-seq").start()
    }

    private fun handleControl(text: String, transport: String) {
        val obj = RigProtocol.parse(text)
        if (obj == null) { RigLog.w("RX control unparseable transport=$transport len=${text.length} head=${text.take(140)}"); return }
        val type = obj.get("type")?.asString ?: "?"
        if (type == "state") {
            val v = obj.getAsJsonObject("data") ?: JsonObject()
            val st = ModelsParser.parseEngineState(v)
            val merged = mergeState(st)
            val newName = merged.presetName
            val changed = newName.isNotEmpty() && newName != lastPresetName
            if (changed) {
                RigLog.i("preset changed: '${lastPresetName}' -> '${newName}' (request param.list)")
                lastPresetName = newName
                send(RigProtocol.paramList())
            } else if (newName.isNotEmpty()) {
                lastPresetName = newName
            }
            logState(merged, "state-push")
            onState?.invoke(merged)
        } else if (type == "rep") {
            val orig = RigProtocol.origOp(obj)
            val v = RigProtocol.value(obj)
            RigLog.i("RX rep orig_op=$orig keys=${v.keySet().take(10)}")
            if (orig == "preset.load") {
                RigLog.i("preset.load reply -> refreshing param.list + engine.state")
                send(RigProtocol.paramList())
                send(RigProtocol.engineState())
            }
            if (orig == "preset.list") {
                val presetsArr = v.getAsJsonArray("presets")
                val cats = v.getAsJsonObject("categories")
                val catKeys = cats?.keySet()?.joinToString(",") ?: "<none>"
                val offset = try { v.get("offset")?.asInt ?: 0 } catch (_: Throwable) { 0 }
                val total = try { v.get("count")?.asInt ?: (presetsArr?.size() ?: 0) } catch (_: Throwable) { presetsArr?.size() ?: 0 }
                val hasMore = try { v.get("has_more")?.asBoolean ?: false } catch (_: Throwable) { false }
                val parsedPage = try { presetsArr?.map { ModelsParser.parsePreset(it.asJsonObject) } ?: emptyList() } catch (_: Throwable) { emptyList() }
                val accumulated: Int
                synchronized(presetAccum) {
                    if (offset == 0) { presetAccum.clear(); requestedPresetOffsets.clear() }
                    for (p in parsedPage) { val key = if (p.path.isNotEmpty()) p.path else p.name; if (!presetAccum.containsKey(key)) presetAccum[key] = p }
                    lastPresetList = presetAccum.values.toList(); lastPresets = lastPresetList; accumulated = lastPresetList.size
                }
                var favCount = 0; var tagged = 0
                for (p in parsedPage) { if (p.favorite) favCount++; if (p.instrument.isNotEmpty() || p.type.isNotEmpty() || p.character.isNotEmpty() || p.amp.isNotEmpty() || p.genre.isNotEmpty() || p.author.isNotEmpty()) tagged++ }
                val catsSummary = if (cats != null) cats.keySet().joinToString(",") { k -> "$k=${cats.getAsJsonArray(k)?.size() ?: 0}" } else "<none>"
                RigLog.i("preset.list: pageOffset=$offset pageSize=${parsedPage.size} accumulated=$accumulated total=$total hasMore=$hasMore favoritesInPage=$favCount taggedInPage=$tagged categories=[$catKeys] cats=[$catsSummary]")
                if (hasMore) {
                    val next = offset + parsedPage.size
                    val shouldRequest = synchronized(presetAccum) { requestedPresetOffsets.add(next) }
                    if (shouldRequest) { RigLog.i("preset.list: requesting next page offset=$next"); send(RigProtocol.presetList(next, 200)) }
                } else {
                    RigLog.i("preset.list: COMPLETE unique=${lastPresetList.size} total=$total")
                }
                val cur = mergeState(ModelsParser.parseEngineState(v))
                onState?.invoke(cur.copy(presets = lastPresetList))
            }
            if (orig == "param.list") {
                val paramsArr = v.getAsJsonArray("params")
                val parsed = try { paramsArr?.map { ModelsParser.parseParam(it.asJsonObject) } ?: emptyList() } catch (_: Throwable) { emptyList() }
                lastParams = parsed
                RigLog.i("param.list: count=${paramsArr?.size() ?: 0}")
                onParams?.invoke(parsed)
            }
            if (v.size() > 0 && (v.has("preset") || v.has("modules") || v.has("inputDb") || v.has("presets") || v.has("params"))) {
                val st = ModelsParser.parseEngineState(v)
                val merged = mergeState(st)
                logState(merged, "rep:$orig")
                onState?.invoke(merged)
            }
            maybeRunIntegrationTest()
        } else {
            RigLog.d("RX control type=$type transport=$transport len=${text.length}")
        }
    }

    private fun mergeState(st: EngineState): EngineState {
        if (st.presets.isNotEmpty()) lastPresets = st.presets
        if (st.modules.isNotEmpty()) lastModules = st.modules
        val presets = if (st.presets.isNotEmpty()) st.presets else lastPresets
        val modules = if (st.modules.isNotEmpty()) st.modules else lastModules
        return if (presets === st.presets && modules === st.modules) st else st.copy(presets = presets, modules = modules)
    }

    private fun logState(st: EngineState, source: String) {
        val t = st.telemetry
        RigLog.i("engine.state($source) preset='${st.presetName}' presets=${st.presets.size} modules=${st.modules.size} inDb=${"%.1f".format(st.inputDb)} outDb=${"%.1f".format(st.outputDb)} clip=${st.clipping} mode=${st.inputMode} gainIn=${st.inputGainDb} gainOut=${st.outputGainDb} gate=${st.gate} bypass=${st.bypass}")
        RigLog.i("telemetry($source) rttMs=${t.rttMs} jitterMs=${t.jitterMs} packetLossPct=${t.packetLossPct} bitrateKbps=${t.bitrateKbps} routeMode=${t.routeMode}")
        RigLog.d("tuner($source) active=${st.tuner.active} note=${st.tuner.note}${st.tuner.octave} cents=${st.tuner.cents} hz=${st.tuner.hz} metro=${st.metronome.enabled}@${st.metronome.bpm}")
    }
}

/** Best-effort duplex audio bridge: mic PCM16 -> WS /ws/audio -> speaker PCM16. */
class AudioDuplex(private val client: RigClient) {
    private val running = AtomicBoolean(false)
    private var recThread: Thread? = null
    private var track: AudioTrack? = null
    @Volatile var sampleRate: Int = 48000 // matches RigNetBridge kAudioRate
    @Volatile var mode: String = "Телефон → ПК → Телефон" // or "Только мониторинг", "Без звука"
    private val txBytes = AtomicLong(0)
    private val rxBytes = AtomicLong(0)
    @Volatile var txKbps: Double = 0.0
    @Volatile var rxKbps: Double = 0.0
    @Volatile var lastError: String = ""

    fun statsSnapshot(): Pair<Double, Double> = txKbps to rxKbps

    fun start() {
        if (running.getAndSet(true)) return
        txBytes.set(0); rxBytes.set(0); txKbps = 0.0; rxKbps = 0.0; lastError = ""
        RigLog.i("AudioDuplex: start sr=$sampleRate mode=$mode")
        startPlayback()
        startCapture()
        startStatsLoop()
    }

    private fun startStatsLoop() {
        Thread({
            var lastTx = 0L; var lastRx = 0L
            while (running.get()) {
                try { Thread.sleep(1000) } catch (_: Throwable) { break }
                val tx = txBytes.get(); val rx = rxBytes.get()
                txKbps = ((tx - lastTx) * 8.0) / 1000.0
                rxKbps = ((rx - lastRx) * 8.0) / 1000.0
                lastTx = tx; lastRx = rx
                RigLog.i("AudioDuplex stats: txKbps=${"%.1f".format(txKbps)} rxKbps=${"%.1f".format(rxKbps)} txBytes=$tx rxBytes=$rx mode=$mode")
            }
        }, "rig-audio-stats").start()
    }

    fun stop() {
        if (!running.getAndSet(false)) return
        RigLog.i("AudioDuplex: stop")
        try { recThread?.interrupt() } catch (_: Throwable) {}
        try { recThread?.join(500) } catch (_: Throwable) {}
        recThread = null
        try { track?.pause(); track?.flush(); track?.release() } catch (_: Throwable) {}
        track = null
    }

    fun isRunning() = running.get()

    fun onIncomingPcm(bytes: ByteArray) {
        if (!running.get()) return
        rxBytes.addAndGet(bytes.size.toLong())
        if (mode == "Без звука") return
        try { track?.write(bytes, 0, bytes.size, AudioTrack.WRITE_NON_BLOCKING) } catch (_: Throwable) {}
    }

    private fun startPlayback() {
        try {
            val ch = AudioFormat.CHANNEL_OUT_STEREO
            val fmt = AudioFormat.ENCODING_PCM_16BIT
            val minBuf = AudioTrack.getMinBufferSize(sampleRate, ch, fmt)
            val bufSize = maxOf(minBuf, sampleRate / 5 * 2) // ~200ms stereo
            val attrs = AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                .build()
            val format = AudioFormat.Builder().setSampleRate(sampleRate).setEncoding(fmt).setChannelMask(ch).build()
            track = AudioTrack.Builder()
                .setAudioAttributes(attrs)
                .setAudioFormat(format)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .setBufferSizeInBytes(bufSize)
                .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
                .build()
            track?.play()
            RigLog.i("AudioDuplex: AudioTrack started sr=$sampleRate ch=stereo buf=$bufSize minBuf=$minBuf state=${track?.state}")
        } catch (t: Throwable) { RigLog.e("AudioDuplex: AudioTrack init failed: ${t.message}", t) }
    }

    private fun startCapture() {
        recThread = Thread({
            var recorder: AudioRecord? = null
            try {
                val ch = AudioFormat.CHANNEL_IN_MONO
                val fmt = AudioFormat.ENCODING_PCM_16BIT
                val minBuf = AudioRecord.getMinBufferSize(sampleRate, ch, fmt)
                val bufSize = maxOf(minBuf, sampleRate / 5)
                recorder = AudioRecord(MediaRecorder.AudioSource.VOICE_RECOGNITION, sampleRate, ch, fmt, bufSize)
                if (recorder.state != AudioRecord.STATE_INITIALIZED) {
                    RigLog.e("AudioDuplex: AudioRecord init failed state=${recorder.state}")
                    return@Thread
                }
                recorder.startRecording()
                RigLog.i("AudioDuplex: AudioRecord started sr=$sampleRate buf=$bufSize")
                val buf = ByteArray(bufSize.coerceAtMost(4096))
                while (running.get() && !Thread.currentThread().isInterrupted) {
                    val n = recorder.read(buf, 0, buf.size)
                    if (n > 0) {
                        if (mode != "Только мониторинг" && mode != "Без звука") {
                            val chunk = if (n == buf.size) buf else buf.copyOf(n)
                            val ok = client.sendAudioPcm(chunk, channels = 1, sampleRate = sampleRate)
                            if (ok) txBytes.addAndGet(chunk.size.toLong())
                        }
                    } else if (n < 0) {
                        RigLog.w("AudioDuplex: AudioRecord read=$n"); break
                    }
                }
            } catch (t: Throwable) {
                if (running.get()) RigLog.e("AudioDuplex: capture error: ${t.message}", t)
            } finally {
                try { recorder?.stop() } catch (_: Throwable) {}
                try { recorder?.release() } catch (_: Throwable) {}
                RigLog.i("AudioDuplex: capture thread ended")
            }
        }, "rig-audio-cap")
        recThread?.start()
    }
}

private fun qualityLabel(rtt: Double, jitter: Double, loss: Double): Pair<String, Color> {
    return when {
        rtt <= 0 && jitter <= 0 && loss <= 0 -> "Подключитесь к ПК, чтобы увидеть пинг, джиттер и потери." to TextSub
        rtt < 40 && jitter < 10 && loss < 0.5 -> "Сеть тянет игру без задержек. Можно включать аудиомост." to Green
        rtt < 90 && jitter < 25 && loss < 2.0 -> "Для управления и игры обычно достаточно. При просадках уменьшите нагрузку на сеть." to Color(0xFF9BE564)
        rtt < 180 && jitter < 60 && loss < 6.0 -> "Возможны задержки/щелчки. Лучше Wi-Fi рядом с роутером или Bluetooth-управление." to Color(0xFFFFD166)
        else -> "Плохая" to Red
    }
}

private fun qualityHint(rtt: Double, jitter: Double, loss: Double): String {
    return when {
        rtt <= 0 && jitter <= 0 && loss <= 0 -> "Подключитесь к ПК, чтобы увидеть пинг, джиттер и потери."
        rtt < 40 && jitter < 10 && loss < 0.5 -> "Сеть тянет игру без задержек. Можно включать аудиомост."
        rtt < 90 && jitter < 25 && loss < 2.0 -> "Для управления и игры обычно достаточно. При просадках уменьшите нагрузку на сеть."
        rtt < 180 && jitter < 60 && loss < 6.0 -> "Возможны задержки/щелчки. Лучше Wi-Fi рядом с роутером или Bluetooth-управление."
        else -> "Сеть слабая для живого аудио. Используйте управление без аудиомоста или улучшите соединение."
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun RigApp() {
    val context = androidx.compose.ui.platform.LocalContext.current
    val rig = remember { RigClient(context) }
    val bt = remember { RigBtClient(context) }
    val duplex = remember { AudioDuplex(rig) }
    val drawerState = rememberDrawerState(initialValue = DrawerValue.Closed)
    val scope = rememberCoroutineScope()

    var connected by remember { mutableStateOf(false) }
    var everConnected by remember { mutableStateOf(false) }
    var transport by remember { mutableStateOf("Wi-Fi LAN") }
    var btName by remember { mutableStateOf("DESKTOP-B5FELII") }
    var host by remember { mutableStateOf("") }
    var portText by remember { mutableStateOf("8071") }
    var mode by remember { mutableStateOf(ScreenMode.RACK) }
    var connectOpen by remember { mutableStateOf(false) }
    var presetsOpen by remember { mutableStateOf(false) }
    var state by remember { mutableStateOf(EngineState()) }
    val tunerUi by tunerUiFlow.collectAsState()
    var params by remember { mutableStateOf(listOf<ParamItem>()) }

    fun send(json: String) { if (transport == "Bluetooth") bt.send(json) else rig.send(json) }
    fun refreshState() { send(RigProtocol.engineState()) }

    DisposableEffect(rig, bt) {
        val onConn: (Boolean) -> Unit = { c -> connected = c; if (c) { everConnected = true; send(RigProtocol.presetList()); send(RigProtocol.engineState()); send(RigProtocol.paramList()) } }
        val onSt: (EngineState) -> Unit = { val nt = it.tuner; if (tunerUiFlow.value != nt) tunerUiFlow.value = nt; state = it }
        val onP: (List<ParamItem>) -> Unit = { params = it }
        rig.onConnected = onConn; rig.onState = onSt; rig.onParams = onP; rig.onAudioFrame = { bytes -> duplex.onIncomingPcm(bytes) }
        bt.onConnected = onConn; bt.onState = onSt; bt.onParams = onP
        onDispose { duplex.stop(); rig.close(); bt.close() }
    }

    LaunchedEffect(Unit) {
        if (RigBtClient.AUTO_BT) {
            transport = "Bluetooth"
            RigLog.i("UI auto-connect BT (auto_bt=1) -> DESKTOP-B5FELII")
            bt.logPairedDevices(); bt.connectToPairedName("DESKTOP-B5FELII")
        } else if (RigClient.TEST_CMD.isNotEmpty()) {
            RigLog.i("UI auto-connect Wi-Fi for test_cmd=${RigClient.TEST_CMD} -> $host:$portText")
            rig.connect(host, portText.toIntOrNull() ?: 8071)
        }
    }
    LaunchedEffect(connected) { while (connected) { refreshState(); delay(1000) } }
    LaunchedEffect(mode) {
        if (mode == ScreenMode.TUNER) {
            RigLog.i("Tuner screen opened -> tuner.set enabled=true")
            send(RigProtocol.setToggle("tuner", true))
        } else {
            // when leaving tuner screen, disable to save CPU
            // (safe to send; PC ignores if already off)
            send(RigProtocol.setToggle("tuner", false))
        }
    }

    val drawerContent: @Composable () -> Unit = {
        ModalDrawerSheet(drawerContainerColor = Card1, drawerContentColor = TextMain, modifier = Modifier.width(300.dp)) {
            Spacer(Modifier.height(18.dp))
            Text("Rig-phone", color = TextMain, fontSize = 22.sp, fontWeight = FontWeight.Bold, modifier = Modifier.padding(horizontal = 18.dp))
            Text("Dark Studio", color = TextSub, fontSize = 12.sp, modifier = Modifier.padding(horizontal = 18.dp))
            Spacer(Modifier.height(12.dp))
            HorizontalDivider(color = Stroke)
            Spacer(Modifier.height(8.dp))
            ScreenMode.values().forEach { m ->
                val selected = mode == m
                NavigationDrawerItem(
                    label = { Text(m.title, maxLines = 2, overflow = TextOverflow.Ellipsis) },
                    selected = selected,
                    onClick = { mode = m; scope.launch { drawerState.close() } },
                    icon = {
                        val ic = when (m) {
                            ScreenMode.RACK -> Icons.Default.ViewModule
                            ScreenMode.AUDIO -> Icons.Default.GraphicEq
                            ScreenMode.PLUGINS -> Icons.Default.Tune
                            ScreenMode.VGUITAR -> Icons.Default.MusicNote
                            ScreenMode.TUNER -> Icons.Default.Speed
                        }
                        Icon(ic, contentDescription = null)
                    },
                    modifier = Modifier.padding(NavigationDrawerItemDefaults.ItemPadding),
                    colors = NavigationDrawerItemDefaults.colors(
                        selectedContainerColor = Blue.copy(alpha = 0.22f),
                        selectedIconColor = Cyan, selectedTextColor = TextMain,
                        unselectedIconColor = TextSub, unselectedTextColor = TextSub
                    )
                )
            }
            Spacer(Modifier.weight(1f))
            HorizontalDivider(color = Stroke)
            Text("ПК: ${state.presetName.ifEmpty { "—" }}", color = TextSub, fontSize = 12.sp, modifier = Modifier.padding(16.dp), maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
    }

    ModalNavigationDrawer(drawerState = drawerState, drawerContent = drawerContent) {
        Scaffold(
            containerColor = Bg,
            topBar = {
                Column(Modifier.fillMaxWidth().background(Card1)) {
                    Row(Modifier.fillMaxWidth().height(52.dp).padding(horizontal = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                        IconButton(onClick = { scope.launch { drawerState.open() } }, modifier = Modifier.size(44.dp)) {
                            Icon(Icons.Default.Menu, contentDescription = "Меню", tint = TextMain)
                        }
                        Text("Rig PK", color = TextMain, fontWeight = FontWeight.Bold, fontSize = 17.sp, modifier = Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis)
                        CompactPill("Байпас", state.bypass, Red) { send(RigProtocol.setToggle("bypass", !state.bypass)); refreshState() }
                        Spacer(Modifier.width(6.dp))
                        CompactPill("Гейт", state.gate, Cyan) { send(RigProtocol.setToggle("gate", !state.gate)); refreshState() }
                        Spacer(Modifier.width(6.dp))
                        ConnPill(connected = connected, transport = transport) { connectOpen = true }
                    }
                    ThinLevelBar(state)
                }
            },
            bottomBar = {
                if (everConnected || connected) {
                    BottomPresetBar(
                        presetName = state.presetName.ifEmpty { "Нет пресета" },
                        isFavorite = state.presets.firstOrNull { it.current }?.favorite ?: false,
                        onPrev = { send(RigProtocol.presetPrev()); refreshState() },
                        onNext = { send(RigProtocol.presetNext()); refreshState() },
                        onToggleFav = { send(RigProtocol.presetToggleFavorite()); send(RigProtocol.presetList()); refreshState() },
                        onOpenPresets = { presetsOpen = true; send(RigProtocol.presetList()) }
                    )
                }
            }
        ) { pad ->
            Box(Modifier.fillMaxSize().padding(pad)) {
                if (!everConnected && !connected) {
                    ConnectScreen(
                        transport = transport, host = host, portText = portText, btName = btName,
                        onTransport = { transport = it }, onHost = { host = it }, onPort = { portText = it }, onBtName = { btName = it },
                        onConnect = {
                            if (transport == "Bluetooth") { bt.logPairedDevices(); bt.connectToPairedName(btName) }
                            else { rig.connect(host, portText.toIntOrNull() ?: 8071) }
                        }
                    )
                } else {
                    when (mode) {
                        ScreenMode.RACK -> RackScreen(state = state, params = params, connected = connected, onParam = { id, v -> send(RigProtocol.paramSet(id, v)) }, onRefreshParams = { send(RigProtocol.paramList()) })
                        ScreenMode.AUDIO -> AudioSettingsScreen(state = state, connected = connected, transport = transport, duplex = duplex,
                            onConnect = { if (transport == "Bluetooth") { bt.logPairedDevices(); bt.connectToPairedName(btName) } else rig.connect(host, portText.toIntOrNull() ?: 8071) },
                            onDisconnect = { duplex.stop(); rig.close(); bt.close(); connected = false },
                            onInGain = { send(RigProtocol.setInputGainDb(it)) }, onOutGain = { send(RigProtocol.setOutputGainDb(it)) },
                            onInputMode = { m -> send(RigProtocol.setInputMode(m)) })
                        ScreenMode.PLUGINS -> PluginsScreen(state = state, params = params, connected = connected, transport = transport, host = host, portText = portText, btName = btName,
                            onTransport = { transport = it }, onHost = { host = it }, onPort = { portText = it }, onBtName = { btName = it },
                            onConnect = { if (transport == "Bluetooth") { bt.logPairedDevices(); bt.connectToPairedName(btName) } else rig.connect(host, portText.toIntOrNull() ?: 8071) },
                            onDisconnect = { duplex.stop(); rig.close(); bt.close(); connected = false },
                            onRefreshParams = { send(RigProtocol.paramList()) },
                            onParam = { id, v -> send(RigProtocol.paramSet(id, v)) })
                        ScreenMode.VGUITAR -> VirtualGuitarScreen(onNoteOn = { s,f,m,v -> send(RigProtocol.vguitarNoteOn(s,f,m,v)) }, onNoteOff = { s -> send(RigProtocol.vguitarNoteOff(s)) }, onAllOff = { send(RigProtocol.vguitarAllOff()) })
                        ScreenMode.TUNER -> TunerMetronomeScreen(
                            tuner = tunerUi,
                            metronome = state.metronome,
                            onSetMetro = { en,bpm,beats,vol -> send(RigProtocol.metronomeSet(en,bpm,beats,vol)); refreshState() },
                            onTap = { send(RigProtocol.metronomeTap()) },
                            onTunerInstrument = { send(RigProtocol.tunerSetInstrument(it)) },
                            onTunerPreset = { send(RigProtocol.tunerSetTuning(it)) },
                            onTunerAuto = { send(RigProtocol.tunerSetAuto(it)) },
                            onTunerSelectString = { send(RigProtocol.tunerSelectString(it)) },
                        )
                    }
                }

                if (connectOpen) ConnectDialog(host = host, portText = portText, connected = connected,
                    transport = transport, btName = btName,
                    onHost = { host = it }, onPort = { portText = it },
                    onTransport = { transport = it }, onBtName = { btName = it },
                    onDismiss = { connectOpen = false },
                    onConnect = {
                        if (transport == "Bluetooth") { RigLog.i("UI connect tap BT nameHint=$btName"); bt.logPairedDevices(); bt.connectToPairedName(btName) }
                        else { RigLog.i("UI connect tap Wi-Fi host=$host port=$portText"); rig.connect(host, portText.toIntOrNull() ?: 8071) }
                        connectOpen = false
                    },
                    onDisconnect = { RigLog.i("UI disconnect tap transport=$transport"); duplex.stop(); rig.close(); bt.close(); connected = false; connectOpen = false })
                if (presetsOpen) PresetSheet(state = state, onDismiss = { presetsOpen = false },
                    onLoad = { send(RigProtocol.presetLoad(it)); refreshState(); presetsOpen = false },
                    onToggleFav = { send(RigProtocol.presetToggleFavorite(it)); send(RigProtocol.presetList()); refreshState() })
            }
        }
    }
}

@Composable
fun CompactPill(label: String, active: Boolean, activeColor: Color, onClick: () -> Unit) {
    Surface(onClick = onClick, shape = RoundedCornerShape(18.dp),
        color = if (active) activeColor.copy(alpha = 0.20f) else Card2,
        border = BorderStroke(1.dp, if (active) activeColor else Stroke),
        modifier = Modifier.height(34.dp)) {
        Box(Modifier.padding(horizontal = 12.dp), contentAlignment = Alignment.Center) {
            Text(label, color = if (active) activeColor else TextSub, fontSize = 12.sp, fontWeight = FontWeight.SemiBold, maxLines = 1)
        }
    }
}

@Composable
fun ConnPill(connected: Boolean, transport: String, onClick: () -> Unit) {
    val color = if (connected) Green else Red
    val text = when { connected && transport == "Bluetooth" -> "BT"; connected -> "Wi-Fi"; else -> "Нет" }
    Surface(onClick = onClick, shape = RoundedCornerShape(18.dp), color = Card2,
        border = BorderStroke(1.dp, color.copy(alpha = 0.7f)), modifier = Modifier.height(34.dp)) {
        Row(Modifier.padding(horizontal = 10.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.size(7.dp).background(color, CircleShape))
            Spacer(Modifier.width(6.dp))
            Text(text, color = color, fontSize = 12.sp, fontWeight = FontWeight.SemiBold, maxLines = 1)
        }
    }
}

@Composable
fun ThinLevelBar(state: EngineState) {
    Row(Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        LevelMeter("IN", state.inputDb, state.clipping, Modifier.weight(1f))
        Spacer(Modifier.width(10.dp))
        LevelMeter("OUT", state.outputDb, state.clipping, Modifier.weight(1f))
    }
}

@Composable
fun LevelMeter(label: String, db: Double, clipping: Boolean, modifier: Modifier = Modifier) {
    val norm = ((db + 60.0) / 60.0).coerceIn(0.0, 1.0).toFloat()
    Row(modifier, verticalAlignment = Alignment.CenterVertically) {
        Text(label, color = TextSub, fontSize = 10.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.width(28.dp))
        Box(Modifier.weight(1f).height(8.dp).clip(RoundedCornerShape(4.dp)).background(Stroke)) {
            Box(Modifier.fillMaxHeight().fillMaxWidth(norm).background(Brush.horizontalGradient(listOf(Green, Cyan, if (clipping) Red else Cyan))))
        }
        Spacer(Modifier.width(6.dp))
        Text(if (clipping) "CLIP" else "${db.roundToInt()}dB", color = if (clipping) Red else TextSub, fontSize = 9.sp, maxLines = 1)
    }
}

@Composable
fun ConnectScreen(transport: String, host: String, portText: String, btName: String,
                  onTransport: (String) -> Unit, onHost: (String) -> Unit, onPort: (String) -> Unit, onBtName: (String) -> Unit,
                  onConnect: () -> Unit) {
    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        Column(Modifier.padding(20.dp).fillMaxWidth().background(Card1, CardShape).border(1.dp, Stroke, CardShape).padding(20.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text("\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u0435 \u043a Rig PK", color = TextMain, fontSize = 22.sp, fontWeight = FontWeight.Bold)
            Text("\u0412\u044b\u0431\u0435\u0440\u0438\u0442\u0435 \u0441\u043f\u043e\u0441\u043e\u0431 \u0441\u0432\u044f\u0437\u0438 \u0441 \u041f\u041a (Rig PK).", color = TextSub, fontSize = 13.sp)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                listOf("Wi-Fi LAN", "Bluetooth").forEach { v ->
                    FilterChip(selected = transport == v, onClick = { onTransport(v) }, label = { Text(v) }, modifier = Modifier.heightIn(min = MinTouch))
                }
            }
            if (transport == "Bluetooth") {
                OutlinedTextField(value = btName, onValueChange = onBtName, label = { Text("\u0418\u043c\u044f \u0441\u043f\u0430\u0440\u0435\u043d\u043d\u043e\u0433\u043e \u041f\u041a") }, singleLine = true, modifier = Modifier.fillMaxWidth())
                Text("\u041f\u041a \u0434\u043e\u043b\u0436\u0435\u043d \u0431\u044b\u0442\u044c \u0441\u043f\u0430\u0440\u0435\u043d \u0432 Android/Windows. SPP 00001101-...", color = TextSub, fontSize = 11.sp)
            } else {
                OutlinedTextField(value = host, onValueChange = onHost, label = { Text("IP \u041f\u041a") }, singleLine = true, modifier = Modifier.fillMaxWidth())
                OutlinedTextField(value = portText, onValueChange = onPort, label = { Text("\u041f\u043e\u0440\u0442 (8071)") }, singleLine = true, modifier = Modifier.fillMaxWidth())
                Text("\u041f\u0440\u0438 \u0432\u043a\u043b\u044e\u0447\u0451\u043d\u043d\u043e\u043c 4G \u0441\u043e\u043a\u0435\u0442 \u0431\u0443\u0434\u0435\u0442 \u043f\u0440\u0438\u0432\u044f\u0437\u0430\u043d \u043a Wi-Fi (LAN).", color = TextSub, fontSize = 11.sp)
            }
            Button(onClick = onConnect, modifier = Modifier.fillMaxWidth().heightIn(min = MinTouch), colors = ButtonDefaults.buttonColors(containerColor = Blue)) {
                Text("\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u044c", color = Color.White, fontWeight = FontWeight.SemiBold)
            }
        }
    }
}

@Composable
fun BottomPresetBar(presetName: String, isFavorite: Boolean, onPrev: () -> Unit, onNext: () -> Unit, onToggleFav: () -> Unit, onOpenPresets: () -> Unit) {
    Surface(color = Card1, tonalElevation = 2.dp) {
        Row(Modifier.fillMaxWidth().padding(horizontal = 8.dp, vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = onPrev, modifier = Modifier.size(42.dp)) { Icon(Icons.Default.ChevronLeft, "\u041f\u0440\u0435\u0434\u044b\u0434\u0443\u0449\u0438\u0439", tint = TextMain) }
            Text(
                presetName,
                color = TextMain, fontSize = 14.sp, fontWeight = FontWeight.SemiBold,
                maxLines = 1, overflow = TextOverflow.Ellipsis, softWrap = false,
                modifier = Modifier.weight(1f).clickable { onOpenPresets() }.padding(horizontal = 6.dp)
            )
            IconButton(onClick = onToggleFav, modifier = Modifier.size(42.dp)) {
                Icon(if (isFavorite) Icons.Default.Star else Icons.Default.StarBorder, "\u0418\u0437\u0431\u0440\u0430\u043d\u043d\u043e\u0435", tint = if (isFavorite) Color(0xFFFFD166) else TextSub)
            }
            IconButton(onClick = onNext, modifier = Modifier.size(42.dp)) { Icon(Icons.Default.ChevronRight, "\u0421\u043b\u0435\u0434\u0443\u044e\u0449\u0438\u0439", tint = TextMain) }
            Spacer(Modifier.width(4.dp))
            Button(onClick = onOpenPresets, modifier = Modifier.height(40.dp), shape = ChipShape, contentPadding = PaddingValues(horizontal = 12.dp),
                colors = ButtonDefaults.buttonColors(containerColor = Blue)) { Text("\u041f\u0440\u0435\u0441\u0435\u0442\u044b", color = Color.White, fontSize = 12.sp, maxLines = 1) }
        }
    }
}


@Composable
fun RackScreen(state: EngineState, params: List<ParamItem>, connected: Boolean = true, onParam: (Int, Double) -> Unit, onRefreshParams: () -> Unit = {}) {
    LaunchedEffect(state.presetName, state.modules.size) { if (params.isEmpty()) onRefreshParams() }
    LazyColumn(Modifier.fillMaxSize().padding(10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        item {
            Text("\u0421\u0442\u043e\u0439\u043a\u0430 \u043f\u0440\u0435\u0441\u0435\u0442\u0430", color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold)
            Text(state.presetName.ifEmpty { "\u2014" }, color = Cyan, fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
            if (!connected) Text("\u041d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438 \u0441 \u041f\u041a \u2014 \u043f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u044e \u043f\u043e\u0441\u043b\u0435\u0434\u043d\u0435\u0435 \u0441\u043e\u0441\u0442\u043e\u044f\u043d\u0438\u0435. \u0410\u0432\u0442\u043e\u043f\u0435\u0440\u0435\u043f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u0435\u2026", color = Color(0xFFFFD166), fontSize = 12.sp)
        }
        if (state.modules.isEmpty()) {
            item { EmptyCard("\u041c\u043e\u0434\u0443\u043b\u0438 \u043d\u0435 \u043f\u043e\u043b\u0443\u0447\u0435\u043d\u044b. \u041d\u0430\u0436\u043c\u0438\u0442\u0435 \u00ab\u041e\u0431\u043d\u043e\u0432\u0438\u0442\u044c\u00bb, \u0434\u043e\u0436\u0434\u0438\u0442\u0435\u0441\u044c \u0437\u0430\u0433\u0440\u0443\u0437\u043a\u0438 \u043f\u0440\u0435\u0441\u0435\u0442\u0430 \u043d\u0430 \u041f\u041a.") }
            item { Button(onClick = { onRefreshParams() }, colors = ButtonDefaults.buttonColors(containerColor = Blue)) { Text("\u041e\u0431\u043d\u043e\u0432\u0438\u0442\u044c \u043f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b", color = Color.White) } }
        } else {
            items(state.modules, key = { "${it.slotIndex}_${it.name}" }) { m ->
                val mParams = params.filter { p -> m.paramIdMin >= 0 && m.paramIdMax >= m.paramIdMin && p.id in m.paramIdMin..m.paramIdMax }
                ModuleRackCard(m, mParams, onParam)
            }
        }
        if (params.isNotEmpty() && state.modules.isEmpty()) {
            item { Text("\u041f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b \u043f\u0440\u0435\u0441\u0435\u0442\u0430", color = TextMain, fontWeight = FontWeight.SemiBold) }
            items(params.take(60), key = { it.id }) { p -> ParamRow(p, onParam) }
        }
        item { Spacer(Modifier.height(16.dp)) }
    }
}

private fun isTechnicalParam(title: String): Boolean {
    val t = title.lowercase()
    val keys = listOf("power", "vac", "sag", "variac", "bias", "tube", "50/60", "60 hz", "50 hz", "hiss", "hum", "ripple", "saturation", "resonance freq", "bright cap", "circuit", "voltage")
    return keys.any { it in t }
}

@Composable
fun ModuleRackCard(m: ModuleItem, params: List<ParamItem>, onParam: (Int, Double) -> Unit) {
    var expanded by remember(m.name, m.slotIndex) { mutableStateOf(true) }
    var showAll by remember(m.name, m.slotIndex) { mutableStateOf(false) }
    val accent = moduleColor(m.name)
    val mainParams = remember(params) { params.filter { !isTechnicalParam(it.title) } }
    val techParams = remember(params) { params.filter { isTechnicalParam(it.title) } }
    val shown = if (showAll || mainParams.isEmpty()) params else mainParams
    Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape)) {
        Row(Modifier.fillMaxWidth().heightIn(min = 52.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.width(6.dp).height(52.dp).background(accent, RoundedCornerShape(topStart = 16.dp, bottomStart = if (expanded) 0.dp else 16.dp)))
            Spacer(Modifier.width(10.dp))
            Column(Modifier.weight(1f).padding(vertical = 8.dp)) {
                Text(m.name, color = TextMain, fontWeight = FontWeight.SemiBold, fontSize = 15.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(if (m.bypass) "BYPASS" else "ON", color = if (m.bypass) TextSub else Green, fontSize = 10.sp, fontWeight = FontWeight.Bold)
            }
            Box(Modifier.padding(end = 4.dp).size(34.dp).background(if (m.bypass) Card1 else accent.copy(alpha = 0.18f), CircleShape)
                .border(1.dp, if (m.bypass) Stroke else accent, CircleShape), contentAlignment = Alignment.Center) {
                Box(Modifier.size(8.dp).background(if (m.bypass) TextSub else accent, CircleShape))
            }
            IconButton(onClick = { expanded = !expanded }, modifier = Modifier.size(40.dp)) {
                Icon(if (expanded) Icons.Default.ExpandLess else Icons.Default.ExpandMore, contentDescription = "\u0421\u0432\u0435\u0440\u043d\u0443\u0442\u044c", tint = TextSub)
            }
        }
        if (expanded) {
            HorizontalDivider(color = Stroke)
            if (params.isEmpty()) {
                Text("\u041d\u0435\u0442 \u043f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u043e\u0432 \u0434\u043b\u044f \u044d\u0442\u043e\u0433\u043e \u043c\u043e\u0434\u0443\u043b\u044f", color = TextSub, fontSize = 12.sp, modifier = Modifier.padding(12.dp))
            } else {
                val rows = shown.chunked(3)
                Column(Modifier.fillMaxWidth().padding(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    rows.forEach { row ->
                        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            row.forEach { p ->
                                Box(Modifier.weight(1f)) { KnobControl(p = p, moduleName = m.name, accent = accent, onChange = { onParam(p.id, it) }) }
                            }
                            repeat(3 - row.size) { Spacer(Modifier.weight(1f)) }
                        }
                    }
                    if (techParams.isNotEmpty() && mainParams.isNotEmpty()) {
                        TextButton(onClick = { showAll = !showAll }, modifier = Modifier.align(Alignment.CenterHorizontally)) {
                            Text(if (showAll) "\u0421\u043a\u0440\u044b\u0442\u044c \u0442\u0435\u0445. \u043f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b" else "\u0412\u0441\u0435 \u043f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b (${techParams.size})", color = TextSub, fontSize = 12.sp)
                        }
                    }
                }
            }
        }
    }
}

private fun stripModulePrefix(paramTitle: String, moduleName: String): String {
    var t = paramTitle.trim()
    val m = moduleName.trim()
    if (m.isNotEmpty()) {
        val prefixes = listOf("$m ", "$m:", "$m -", "${m}_", m)
        for (pfx in prefixes) {
            if (t.startsWith(pfx, ignoreCase = true)) { t = t.removeRange(0, pfx.length).trim().trimStart(':','-','_',' '); break }
        }
    }
    if (t.length > 18) {
        val parts = t.split(" ", limit = 2)
        if (parts.size == 2 && parts[0].length <= 10 && parts[1].isNotBlank()) t = parts[1]
    }
    return t.ifBlank { paramTitle.ifBlank { "Param" } }
}

@Composable
fun KnobControl(p: ParamItem, moduleName: String, accent: Color, onChange: (Double) -> Unit) {
    var v by remember(p.id, p.value) { mutableStateOf(p.value.toFloat().coerceIn(0f, 1f)) }
    val display = p.valueString.ifBlank { "%.2f".format(v) }
    val label = stripModulePrefix(p.title.ifBlank { "P${p.id}" }, moduleName)
    Column(Modifier.fillMaxWidth().padding(vertical = 2.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        Text(label, color = TextSub, fontSize = 10.sp, maxLines = 1, overflow = TextOverflow.Ellipsis, textAlign = TextAlign.Center, modifier = Modifier.padding(horizontal = 2.dp))
        Spacer(Modifier.height(4.dp))
        Box(
            modifier = Modifier.size(72.dp).pointerInput(p.id) {
                detectDragGestures(
                    onDragStart = { }, onDragEnd = { }, onDragCancel = { },
                    onDrag = { change, dragAmount ->
                        change.consume()
                        val delta = ((-dragAmount.y) + (dragAmount.x * 0.35f)) / 220f
                        v = (v + delta).coerceIn(0f, 1f)
                        onChange(v.toDouble())
                    }
                )
            },
            contentAlignment = Alignment.Center
        ) {
            Canvas(Modifier.fillMaxSize()) {
                val strokeW = 5.dp.toPx()
                val arcInset = strokeW / 2f + 2.dp.toPx()
                val arcSize = Size(size.width - arcInset * 2, size.height - arcInset * 2)
                val topLeft = Offset(arcInset, arcInset)
                val startAngle = 135f
                val sweepTotal = 270f
                drawArc(color = Color(0xFF3A3D44), startAngle = startAngle, sweepAngle = sweepTotal, useCenter = false, topLeft = topLeft, size = arcSize, style = DrawStroke(width = strokeW, cap = StrokeCap.Round))
                drawArc(color = accent, startAngle = startAngle, sweepAngle = sweepTotal * v, useCenter = false, topLeft = topLeft, size = arcSize, style = DrawStroke(width = strokeW, cap = StrokeCap.Round))
                val center = Offset(size.width / 2f, size.height / 2f)
                val bodyR = (size.minDimension / 2f) - arcInset - 7.dp.toPx()
                drawCircle(brush = Brush.radialGradient(colors = listOf(Color(0xFF3A3E46), Color(0xFF2E3138), Color(0xFF14161A)), center = Offset(center.x - bodyR * 0.25f, center.y - bodyR * 0.25f), radius = bodyR * 1.4f), radius = bodyR, center = center)
                drawCircle(color = Color(0xFF6A6F78), radius = bodyR, center = center, style = DrawStroke(width = 1.5.dp.toPx()))
                drawCircle(color = Color(0xFF0D0F12), radius = bodyR * 0.82f, center = center, style = DrawStroke(width = 1.dp.toPx()))
                val ang = Math.toRadians((startAngle + sweepTotal * v).toDouble())
                val p1 = Offset(center.x + cos(ang).toFloat() * bodyR * 0.20f, center.y + sin(ang).toFloat() * bodyR * 0.20f)
                val p2 = Offset(center.x + cos(ang).toFloat() * bodyR * 0.78f, center.y + sin(ang).toFloat() * bodyR * 0.78f)
                drawLine(color = Color.White, start = p1, end = p2, strokeWidth = 2.5.dp.toPx(), cap = StrokeCap.Round)
                drawCircle(color = Color(0xFF1A1C20), radius = bodyR * 0.16f, center = center)
                drawCircle(color = Color(0xFF6A6F78), radius = bodyR * 0.16f, center = center, style = DrawStroke(width = 1.dp.toPx()))
            }
        }
        Spacer(Modifier.height(4.dp))
        Text(display, color = Cyan, fontSize = 10.sp, maxLines = 1, overflow = TextOverflow.Ellipsis, textAlign = TextAlign.Center)
    }
}

fun moduleColor(name: String): Color {
    val n = name.lowercase()
    return when {
        "amp" in n || "lead" in n || "plex" in n || "solo" in n || "rage" in n || "jump" in n || "fire" in n || "citrus" in n || "grat" in n -> Color(0xFFFFA64D)
        "cab" in n || "match" in n || "control room" in n -> Color(0xFF7DD3FC)
        "delay" in n || "echo" in n -> Color(0xFF60A5FA)
        "reverb" in n -> Color(0xFFA78BFA)
        "dist" in n || "drive" in n || "skream" in n || "chainsaw" in n || "fuzz" in n -> Color(0xFFFF6B6B)
        "eq" in n || "filter" in n -> Color(0xFF34D399)
        "comp" in n || "gate" in n || "limiter" in n -> Color(0xFFFBBF24)
        "split" in n || "mix" in n || "container" in n -> Color(0xFF9CA3AF)
        else -> Blue
    }
}

@Composable
fun AudioSettingsScreen(
    state: EngineState, connected: Boolean, transport: String, duplex: AudioDuplex,
    onConnect: () -> Unit, onDisconnect: () -> Unit,
    onInGain: (Double) -> Unit, onOutGain: (Double) -> Unit, onInputMode: (String) -> Unit,
) {
    val context = androidx.compose.ui.platform.LocalContext.current
    var routeMode by remember { mutableStateOf("\u0422\u0435\u043b\u0435\u0444\u043e\u043d \u2192 \u041f\u041a \u2192 \u0422\u0435\u043b\u0435\u0444\u043e\u043d") }
    var bridgeOn by remember { mutableStateOf(duplex.isRunning()) }
    var localTxKbps by remember { mutableStateOf(0.0) }
    var localRxKbps by remember { mutableStateOf(0.0) }
    LaunchedEffect(bridgeOn) {
        while (bridgeOn) {
            localTxKbps = duplex.txKbps; localRxKbps = duplex.rxKbps
            bridgeOn = duplex.isRunning()
            delay(1000)
        }
        localTxKbps = duplex.txKbps; localRxKbps = duplex.rxKbps
    }
    val tel = state.telemetry
    val shownRtt = if (tel.rttMs > 0) tel.rttMs else 0.0
    val shownKbps = if (tel.bitrateKbps > 0) tel.bitrateKbps else (localTxKbps + localRxKbps)
    val (qLabel, qColor) = qualityLabel(shownRtt, tel.jitterMs, tel.packetLossPct)
    val hint = qualityHint(shownRtt, tel.jitterMs, tel.packetLossPct)

    LazyColumn(Modifier.fillMaxSize().padding(12.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        item {
            Text("\u041d\u0430\u0441\u0442\u0440\u043e\u0439\u043a\u0438 \u0437\u0432\u0443\u043a\u0430 \u0438 \u0410\u0443\u0434\u0438\u043e\u043c\u043e\u0441\u0442", color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold)
            Text("\u041c\u0430\u0440\u0448\u0440\u0443\u0442: \u0442\u0435\u043b\u0435\u0444\u043e\u043d \u2192 \u041f\u041a (Guitar Rig 7) \u2192 \u0442\u0435\u043b\u0435\u0444\u043e\u043d.", color = TextSub, fontSize = 13.sp)
            if (!connected) Text("\u041d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438 \u0441 \u041f\u041a \u2014 \u0443\u043f\u0440\u0430\u0432\u043b\u0435\u043d\u0438\u0435 \u043d\u0435\u0434\u043e\u0441\u0442\u0443\u043f\u043d\u043e, \u043d\u043e \u044d\u043a\u0440\u0430\u043d \u043e\u0442\u043a\u0440\u044b\u0442.", color = Color(0xFFFFD166), fontSize = 12.sp)
        }
        item {
            Text("\u0420\u0435\u0436\u0438\u043c \u043f\u0435\u0440\u0435\u0434\u0430\u0447\u0438 \u0437\u0432\u0443\u043a\u0430", color = TextMain, fontWeight = FontWeight.SemiBold)
            Spacer(Modifier.height(6.dp))
            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf("\u0422\u0435\u043b\u0435\u0444\u043e\u043d \u2192 \u041f\u041a \u2192 \u0422\u0435\u043b\u0435\u0444\u043e\u043d", "\u0422\u043e\u043b\u044c\u043a\u043e \u043c\u043e\u043d\u0438\u0442\u043e\u0440\u0438\u043d\u0433", "\u0411\u0435\u0437 \u0437\u0432\u0443\u043a\u0430").forEach { m ->
                    val sel = routeMode == m
                    Surface(onClick = { routeMode = m; duplex.mode = m }, shape = ChipShape, color = if (sel) Blue.copy(alpha = 0.20f) else Card2, border = BorderStroke(1.dp, if (sel) Blue else Stroke), modifier = Modifier.fillMaxWidth().heightIn(min = MinTouch)) {
                        Row(Modifier.padding(horizontal = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                            RadioButton(selected = sel, onClick = { routeMode = m; duplex.mode = m })
                            Text(m, color = if (sel) TextMain else TextSub, fontSize = 14.sp)
                        }
                    }
                }
            }
        }
        item {
            Button(
                onClick = {
                    if (transport == "Bluetooth") { RigLog.w("Audio bridge unavailable over Bluetooth"); return@Button }
                    if (!connected) { onConnect(); return@Button }
                    val micOk = androidx.core.content.ContextCompat.checkSelfPermission(context, android.Manifest.permission.RECORD_AUDIO) == android.content.pm.PackageManager.PERMISSION_GRANTED
                    if (!micOk) { RigLog.w("Audio bridge: RECORD_AUDIO not granted") }
                    if (bridgeOn) { duplex.stop(); bridgeOn = false } else { duplex.mode = routeMode; duplex.start(); bridgeOn = true }
                },
                modifier = Modifier.fillMaxWidth().heightIn(min = 56.dp), shape = CardShape,
                colors = ButtonDefaults.buttonColors(containerColor = if (bridgeOn) Green else Blue), enabled = transport != "Bluetooth"
            ) {
                Text(when { transport == "Bluetooth" -> "\u0410\u0443\u0434\u0438\u043e\u043c\u043e\u0441\u0442 \u043d\u0435\u0434\u043e\u0441\u0442\u0443\u043f\u0435\u043d \u043f\u043e Bluetooth"; !connected -> "\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u044c\u0441\u044f \u0438 \u0432\u043a\u043b\u044e\u0447\u0438\u0442\u044c \u0430\u0443\u0434\u0438\u043e\u043c\u043e\u0441\u0442"; bridgeOn -> "\u041e\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c \u0430\u0443\u0434\u0438\u043e\u043c\u043e\u0441\u0442 (8072)"; else -> "\u0417\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c \u0430\u0443\u0434\u0438\u043e\u043c\u043e\u0441\u0442 (8072)" }, color = Color.White, fontWeight = FontWeight.Bold)
            }
            val micOk = androidx.core.content.ContextCompat.checkSelfPermission(context, android.Manifest.permission.RECORD_AUDIO) == android.content.pm.PackageManager.PERMISSION_GRANTED
            Text(if (micOk) "\u041c\u0438\u043a\u0440\u043e\u0444\u043e\u043d: \u0440\u0430\u0437\u0440\u0435\u0448\u0451\u043d. \u0414\u0443\u043f\u043b\u0435\u043a\u0441 PCM16 48kHz (mono TX / stereo RX) \u0447\u0435\u0440\u0435\u0437 WS 8072 (Wi-Fi)." else "\u041c\u0438\u043a\u0440\u043e\u0444\u043e\u043d: \u041d\u0415\u0422 \u0440\u0430\u0437\u0440\u0435\u0448\u0435\u043d\u0438\u044f (RECORD_AUDIO). \u0412\u044b\u0434\u0430\u0439\u0442\u0435 \u0440\u0430\u0437\u0440\u0435\u0448\u0435\u043d\u0438\u0435 \u2014 \u0438\u043d\u0430\u0447\u0435 \u0437\u0432\u0443\u043a \u043d\u0435 \u043f\u043e\u0439\u0434\u0451\u0442.", color = if (micOk) TextSub else Red, fontSize = 11.sp)
        }
        item {
            Text("\u041a\u0430\u043d\u0430\u043b / \u0443\u0441\u0438\u043b\u0435\u043d\u0438\u0435", color = TextMain, fontWeight = FontWeight.SemiBold)
            Spacer(Modifier.height(6.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                listOf("L" to "\u041b\u0435\u0432\u044b\u0439", "Stereo" to "\u0421\u0442\u0435\u0440\u0435\u043e", "R" to "\u041f\u0440\u0430\u0432\u044b\u0439").forEach { (v, label) -> ToggleChip(label, state.inputMode == v, { onInputMode(v) }, Modifier.weight(1f), activeColor = Cyan) }
            }
            Spacer(Modifier.height(8.dp))
            SmallGain("\u0412\u0445\u043e\u0434 (Input Gain)", state.inputGainDb, onInGain, Modifier.fillMaxWidth())
            Spacer(Modifier.height(8.dp))
            SmallGain("\u0412\u044b\u0445\u043e\u0434 (Output Gain)", state.outputGainDb, onOutGain, Modifier.fillMaxWidth())
        }
        item {
            Text("\u0410\u043d\u0430\u043b\u0438\u0437 \u043a\u0430\u0447\u0435\u0441\u0442\u0432\u0430 \u0441\u0435\u0442\u0438", color = TextMain, fontWeight = FontWeight.SemiBold)
            Spacer(Modifier.height(6.dp))
            Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, qColor.copy(alpha=0.6f), CardShape).padding(14.dp)) {
                Text(qLabel, color = qColor, fontSize = 24.sp, fontWeight = FontWeight.Bold)
                Spacer(Modifier.height(4.dp))
                Text(hint, color = TextSub, fontSize = 13.sp)
            }
        }
        item { Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { TelemetryCard("\u041f\u0438\u043d\u0433 (RTT)", if (shownRtt > 0) "${shownRtt.roundToInt()} \u043c\u0441" else "—", Modifier.weight(1f)); TelemetryCard("\u0414\u0436\u0438\u0442\u0442\u0435\u0440", "${"%.1f".format(tel.jitterMs)} \u043c\u0441", Modifier.weight(1f)) } }
        item { Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { TelemetryCard("\u041f\u043e\u0442\u0435\u0440\u0438 \u043f\u0430\u043a\u0435\u0442\u043e\u0432", "${"%.1f".format(tel.packetLossPct)} %", Modifier.weight(1f), if (tel.packetLossPct > 1.0) Red else TextMain); TelemetryCard("\u0411\u0438\u0442\u0440\u0435\u0439\u0442", if (shownKbps > 0.1) "${"%.1f".format(shownKbps)} kbps" else "0 kbps", Modifier.weight(1f)) } }
        item { Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { TelemetryCard("TX \u0430\u0443\u0434\u0438\u043e", "${"%.1f".format(localTxKbps)} kbps", Modifier.weight(1f)); TelemetryCard("RX \u0430\u0443\u0434\u0438\u043e", "${"%.1f".format(localRxKbps)} kbps", Modifier.weight(1f)) } }
        item { val routeLabel = when { transport == "Bluetooth" && connected -> "Bluetooth Control"; connected -> "LAN Direct"; else -> "\u041d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438" }; TelemetryCard("\u0420\u0435\u0436\u0438\u043c \u043c\u0430\u0440\u0448\u0440\u0443\u0442\u0430", routeLabel, Modifier.fillMaxWidth(), if (connected) Green else Red) }
        item { Spacer(Modifier.height(16.dp)) }
    }
}

@Composable
fun SmallGain(label: String, valueDb: Double, onChange: (Double) -> Unit, modifier: Modifier = Modifier) {
    Column(modifier.background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(10.dp)) {
        Text("$label: ${"%.1f".format(valueDb)} dB", color = TextSub, fontSize = 12.sp)
        Slider(value = valueDb.toFloat(), onValueChange = { onChange(it.toDouble()) }, valueRange = -24f..12f, colors = SliderDefaults.colors(thumbColor = Cyan, activeTrackColor = Blue, inactiveTrackColor = Stroke), modifier = Modifier.heightIn(min = MinTouch))
    }
}

@Composable
fun TelemetryCard(label: String, value: String, modifier: Modifier = Modifier, valueColor: Color = TextMain) {
    Column(modifier.background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(12.dp)) {
        Text(label, color = TextSub, fontSize = 12.sp)
        Text(value, color = valueColor, fontSize = 20.sp, fontWeight = FontWeight.Bold)
    }
}

@Composable
fun ToggleChip(label: String, active: Boolean, onClick: () -> Unit, modifier: Modifier = Modifier, activeColor: Color = Blue) {
    Surface(onClick = onClick, shape = ChipShape, color = if (active) activeColor.copy(alpha = 0.22f) else Card2, border = BorderStroke(1.dp, if (active) activeColor else Stroke), modifier = modifier.heightIn(min = MinTouch)) {
        Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) { Text(label, color = if (active) activeColor else TextSub, fontSize = 13.sp, fontWeight = FontWeight.SemiBold, maxLines = 1) }
    }
}

@Composable
fun PluginsScreen(state: EngineState, params: List<ParamItem>, connected: Boolean, transport: String,
                  host: String, portText: String, btName: String,
                  onTransport: (String)->Unit, onHost:(String)->Unit, onPort:(String)->Unit, onBtName:(String)->Unit,
                  onConnect: ()->Unit, onDisconnect: ()->Unit, onRefreshParams:()->Unit, onParam:(Int,Double)->Unit) {
    var q by remember { mutableStateOf("") }
    val filtered = remember(params, q) { val qq=q.trim().lowercase(); if (qq.isEmpty()) params else params.filter { it.title.lowercase().contains(qq) || it.id.toString()==qq || it.valueString.lowercase().contains(qq) } }
    LazyColumn(Modifier.fillMaxSize().padding(12.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        item { Text("\u041d\u0430\u0441\u0442\u0440\u043e\u0439\u043a\u0438 \u043f\u043b\u0430\u0433\u0438\u043d\u043e\u0432 \u0438 \u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u044f", color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold) }
        item {
            Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u0435", color = TextMain, fontWeight = FontWeight.SemiBold)
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) { listOf("Wi-Fi LAN","Bluetooth").forEach { v -> FilterChip(selected = transport==v, onClick={onTransport(v)}, label={Text(v)}) } }
                if (transport=="Bluetooth") {
                    OutlinedTextField(value=btName, onValueChange=onBtName, label={Text("\u0418\u043c\u044f \u041f\u041a (paired)")}, singleLine=true, modifier=Modifier.fillMaxWidth())
                } else {
                    OutlinedTextField(value=host, onValueChange=onHost, label={Text("IP \u041f\u041a")}, singleLine=true, modifier=Modifier.fillMaxWidth())
                    OutlinedTextField(value=portText, onValueChange=onPort, label={Text("\u041f\u043e\u0440\u0442")}, singleLine=true, modifier=Modifier.fillMaxWidth())
                    Text("LAN-\u0441\u043e\u043a\u0435\u0442\u044b \u043f\u0440\u0438\u0432\u044f\u0437\u044b\u0432\u0430\u044e\u0442\u0441\u044f \u043a TRANSPORT_WIFI (\u0434\u0430\u0436\u0435 \u043f\u0440\u0438 \u0432\u043a\u043b\u044e\u0447\u0451\u043d\u043d\u043e\u043c 4G).", color = TextSub, fontSize = 11.sp)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Button(onClick=onConnect, modifier=Modifier.weight(1f).heightIn(min=MinTouch), colors=ButtonDefaults.buttonColors(containerColor=Blue)) { Text("\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u044c", color=Color.White) }
                    if (connected) OutlinedButton(onClick=onDisconnect, modifier=Modifier.weight(1f).heightIn(min=MinTouch)) { Text("\u041e\u0442\u043a\u043b\u044e\u0447\u0438\u0442\u044c", color=Red) }
                }
                Text(if (connected) "\u0421\u0442\u0430\u0442\u0443\u0441: \u043f\u043e\u0434\u043a\u043b\u044e\u0447\u0435\u043d\u043e ($transport)" else "\u0421\u0442\u0430\u0442\u0443\u0441: \u043d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438", color = if (connected) Green else Red, fontSize = 12.sp)
            }
        }
        item {
            Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text("\u0411\u0443\u0444\u0435\u0440 / \u0434\u0438\u0441\u043a\u0440\u0435\u0442\u0438\u0437\u0430\u0446\u0438\u044f", color = TextMain, fontWeight = FontWeight.SemiBold)
                Text("\u0423\u043f\u0440\u0430\u0432\u043b\u0435\u043d\u0438\u0435 \u0431\u0443\u0444\u0435\u0440\u043e\u043c/\u0447\u0430\u0441\u0442\u043e\u0442\u043e\u0439 \u0432\u044b\u043f\u043e\u043b\u043d\u044f\u0435\u0442\u0441\u044f \u043d\u0430 \u041f\u041a (Rig PK). \u0422\u0435\u043b\u0435\u0444\u043e\u043d \u043f\u043e\u043a\u0430\u0437\u044b\u0432\u0430\u0435\u0442 \u0442\u0435\u043a\u0443\u0449\u0435\u0435 \u0441\u043e\u0441\u0442\u043e\u044f\u043d\u0438\u0435 \u0441\u0435\u0441\u0441\u0438\u0438.", color = TextSub, fontSize = 12.sp)
                Text("\u0422\u0440\u0430\u043d\u0441\u043f\u043e\u0440\u0442: $transport", color = TextSub, fontSize = 12.sp)
                Text("\u0410\u0443\u0434\u0438\u043e\u043c\u043e\u0441\u0442: WS 8072 (PCM16), \u0443\u043f\u0440\u0430\u0432\u043b\u0435\u043d\u0438\u0435: ${if (transport=="Bluetooth") "RFCOMM SPP" else "WS 8071"}", color = TextSub, fontSize = 12.sp)
            }
        }
        item {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("\u041f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b (${filtered.size}/${params.size})", color = TextMain, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
                TextButton(onClick=onRefreshParams) { Text("\u041e\u0431\u043d\u043e\u0432\u0438\u0442\u044c", color=Cyan) }
            }
            OutlinedTextField(value=q, onValueChange={q=it}, label={Text("\u041f\u043e\u0438\u0441\u043a \u043f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u0430")}, singleLine=true, modifier=Modifier.fillMaxWidth())
        }
        if (filtered.isEmpty()) item { EmptyCard(if (params.isEmpty()) "\u0421\u043f\u0438\u0441\u043e\u043a \u043f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u043e\u0432 \u043f\u0443\u0441\u0442. \u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u0435\u0441\u044c \u0438 \u043d\u0430\u0436\u043c\u0438\u0442\u0435 \u00ab\u041e\u0431\u043d\u043e\u0432\u0438\u0442\u044c\u00bb." else "\u041d\u0438\u0447\u0435\u0433\u043e \u043d\u0435 \u043d\u0430\u0439\u0434\u0435\u043d\u043e.") }
        else items(filtered.take(120), key={it.id}) { p -> ParamRow(p, onParam) }
        item { Spacer(Modifier.height(16.dp)) }
    }
}

@Composable
fun ParamRow(p: ParamItem, onParam: (Int, Double) -> Unit) {
    var v by remember(p.id, p.value) { mutableStateOf(p.value.toFloat().coerceIn(0f,1f)) }
    Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(10.dp)) {
        Row { Text(p.title.ifEmpty { "Param ${p.id}" }, color = TextMain, fontSize = 13.sp, modifier = Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis); Text(p.valueString.ifEmpty { "%.2f".format(v) }, color = Cyan, fontSize = 12.sp) }
        Slider(value = v, onValueChange = { v = it; onParam(p.id, it.toDouble()) }, valueRange = 0f..1f, colors = SliderDefaults.colors(thumbColor = Cyan, activeTrackColor = Blue, inactiveTrackColor = Stroke), modifier = Modifier.heightIn(min = MinTouch))
    }
}

@Composable
fun VirtualGuitarScreen(onNoteOn: (Int, Int, Int, Float) -> Unit, onNoteOff: (Int) -> Unit, onAllOff: () -> Unit) {
    val names = listOf("e", "B", "G", "D", "A", "E")
    val frets = 12
    var instrument by remember { mutableStateOf("Guitar") }
    var tuningName by remember { mutableStateOf("E Standard") }
    var lastMsg by remember { mutableStateOf("\u041d\u0430\u0436\u043c\u0438\u0442\u0435 \u043d\u0430 \u043b\u0430\u0434 \u2014 \u043d\u043e\u0442\u0430 \u0443\u0439\u0434\u0451\u0442 \u0432 Rig PK") }
    Column(Modifier.fillMaxSize().padding(12.dp)) {
        Text("\u0412\u0438\u0440\u0442\u0443\u0430\u043b\u044c\u043d\u0430\u044f \u0433\u0438\u0442\u0430\u0440\u0430", color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold)
        Spacer(Modifier.height(6.dp))
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            SmallSelect("\u0418\u043d\u0441\u0442\u0440\u0443\u043c\u0435\u043d\u0442", instrument, listOf("Guitar","Bass"), { instrument = it }, Modifier.weight(1f))
            SmallSelect("\u0421\u0442\u0440\u043e\u0439", tuningName, listOf("E Standard","Drop D"), { tuningName = it }, Modifier.weight(1f))
        }
        Spacer(Modifier.height(6.dp))
        Text(lastMsg, color = TextSub, fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
        Spacer(Modifier.height(6.dp))
        Column(Modifier.fillMaxWidth().weight(1f).background(Color(0xFF25211E), CardShape).border(1.dp, Stroke, CardShape).padding(6.dp)) {
            Row(Modifier.fillMaxWidth()) { Spacer(Modifier.width(28.dp)); for (f in 0..frets) { Box(Modifier.weight(1f), contentAlignment = Alignment.Center) { Text("$f", color = TextSub, fontSize = 10.sp) } } }
            val dispTuning = if (tuningName == "Drop D") listOf(64,59,55,50,45,38) else listOf(64,59,55,50,45,40)
            for (sIdx in 0 until 6) {
                Row(Modifier.fillMaxWidth().weight(1f), verticalAlignment = Alignment.CenterVertically) {
                    Text(names[sIdx], color = TextSub, fontSize = 12.sp, modifier = Modifier.width(28.dp))
                    for (f in 0..frets) {
                        val midi = dispTuning[sIdx] + f
                        Box(Modifier.weight(1f).fillMaxHeight().padding(2.dp).background(if (f == 0) Card2 else Color(0xFF2C2724), RoundedCornerShape(6.dp)).border(1.dp, Stroke, RoundedCornerShape(6.dp))
                            .pointerInput(sIdx, f, midi) { detectTapGestures(onPress = { onNoteOn(sIdx, f, midi, 0.85f); lastMsg = "Note ON: str=${sIdx+1} fret=$f midi=$midi"; tryAwaitRelease(); onNoteOff(sIdx); lastMsg = "Note OFF: str=${sIdx+1}" }) },
                            contentAlignment = Alignment.Center) { if (f in listOf(3,5,7,9,12) && sIdx == 2) Box(Modifier.size(6.dp).background(TextSub.copy(alpha=0.5f), CircleShape)) }
                    }
                }
            }
        }
        Spacer(Modifier.height(8.dp))
        Button(onClick = onAllOff, modifier = Modifier.fillMaxWidth().heightIn(min = MinTouch), shape = ChipShape, colors = ButtonDefaults.buttonColors(containerColor = Red)) { Text("\u0413\u043b\u0443\u0448\u0438\u0442\u044c \u0432\u0441\u0435 (All Off)", color = Color.White) }
    }
}

@Composable
fun SmallSelect(label: String, value: String, options: List<String>, onSelect: (String) -> Unit, modifier: Modifier = Modifier) {
    var expanded by remember { mutableStateOf(false) }
    Box(modifier) {
        Surface(onClick = { expanded = true }, shape = ChipShape, color = Card2, border = BorderStroke(1.dp, Stroke), modifier = Modifier.fillMaxWidth().heightIn(min = MinTouch)) {
            Row(Modifier.padding(horizontal = 12.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) { Text(label, color = TextSub, fontSize = 10.sp); Text(value, color = TextMain, fontSize = 13.sp, maxLines = 1) }
                Icon(Icons.Default.ArrowDropDown, null, tint = TextSub)
            }
        }
        DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) { options.forEach { o -> DropdownMenuItem(text = { Text(o) }, onClick = { onSelect(o); expanded = false }) } }
    }
}
@Composable
private fun TunerCanvasFastTune(
    note: String,
    octave: Int,
    hz: Double,
    cents: Double,
    targetHz: Double,
    hasSignal: Boolean,
    inTune: Boolean,
    activeStringIndex: Int,
    autoMode: Boolean,
    instrumentId: String,
    strings: List<TunerStringInfo>,
    history: List<Float>,
    onSelectString: (Int) -> Unit = {},
) {
    val accent = if (inTune) Green else Color(0xFFFFA03A)
    Canvas(
        Modifier
            .fillMaxWidth()
            .height(320.dp)
            .clip(RoundedCornerShape(10.dp))
            .background(Color(0xFF121316))
            .pointerInput(strings, instrumentId) {
                detectTapGestures { tap ->
                    val w = size.width.toFloat()
                    val h = size.height.toFloat()
                    val topH = h * 0.40f
                    val headTop = topH + 18f
                    val headHh = h - headTop - 10f
                    val headCx = w * 0.50f
                    val headCy = headTop + headHh * 0.52f
                    val dens = android.content.res.Resources.getSystem().displayMetrics.density
                    val bodyW = 52f * dens
                    val bodyHh2 = 72f * dens
                    val isBass = instrumentId == "bass4" || instrumentId == "bass5"
                    val isUke = instrumentId == "ukulele"
                    val fourInline = isBass || isUke
                    val nStrings = if (strings.isNotEmpty()) strings.size else 6
                    data class P(val bx: Float, val by: Float, val sidx: Int)
                    val pegs = mutableListOf<P>()
                    if (!fourInline) {
                        val leftIdx = listOf(2,1,0)
                        val rightIdx = listOf(3,4,5)
                        for (i in 0..2) {
                            val y = headCy - bodyHh2*0.28f + i*(bodyHh2*0.28f)
                            val lx = headCx - bodyW*0.65f; val rx = headCx + bodyW*0.65f
                            pegs.add(P(lx - 34f, y, leftIdx[i].coerceAtMost(nStrings-1)))
                            pegs.add(P(rx + 34f, y, rightIdx[i].coerceAtMost(nStrings-1)))
                        }
                    } else {
                        val leftCount = (nStrings + 1) / 2
                        val rightCount = nStrings - leftCount
                        for (i in 0 until leftCount) {
                            val sidx = leftCount - 1 - i
                            val y = if (leftCount == 1) headCy else headCy - bodyHh2*0.30f + i*(bodyHh2*0.60f / (leftCount-1).coerceAtLeast(1))
                            pegs.add(P(headCx - bodyW*0.65f - 34f, y, sidx))
                        }
                        for (i in 0 until rightCount) {
                            val sidx = leftCount + i
                            val y = if (rightCount == 1) headCy else headCy - bodyHh2*0.30f + i*(bodyHh2*0.60f / (rightCount-1).coerceAtLeast(1))
                            pegs.add(P(headCx + bodyW*0.65f + 34f, y, sidx))
                        }
                    }
                    var best = -1; var bestD = 1e9f
                    for (p in pegs) {
                        val dx = tap.x - p.bx; val dy = tap.y - p.by
                        val d = dx*dx + dy*dy
                        if (d < bestD) { bestD = d; best = p.sidx }
                    }
                    if (best >= 0 && bestD < 70f*70f) onSelectString(best)
                }
            }
    ) {
        val w = size.width
        val h = size.height
        val topH = h * 0.40f
        val midX = w / 2f
        val midYTop = topH * 0.5f

        // --- top grid ---
        val gridL = 10f; val gridR = w - 10f; val gridT = 10f; val gridB = topH - 10f
        val gridW = gridR - gridL; val gridH = gridB - gridT
        drawRect(Color(0xFF0E1013), topLeft = Offset(gridL, gridT), size = Size(gridW, gridH))
        for (i in -5..5) {
            val x = gridL + gridW / 2f + i * (gridW / 10f)
            drawLine(if (i == 0) Color.White.copy(alpha = 0.7f) else Color(0xFF3C414B), Offset(x, gridT), Offset(x, gridB), strokeWidth = if (i == 0) 2f else 1f)
        }
        for (j in -2..2) {
            val y = gridT + gridH / 2f + j * (gridH / 4f)
            drawLine(if (j == 0) Color(0xFF5A5F69) else Color(0xFF2D3037), Offset(gridL, y), Offset(gridR, y), strokeWidth = 1f)
        }
        // green in-tune band
        val bandPx = (3f / 50f) * (gridW * 0.5f)
        drawRect(Green.copy(alpha = 0.10f), topLeft = Offset(midX - bandPx, gridT), size = Size(bandPx * 2, gridH))

        // history curve (last 64, newest at right)
        if (history.size >= 2) {
            val n = history.size
            var prev: Offset? = null
            for (i in 0 until n) {
                val v = history[i]
                if (v <= -900f) { prev = null; continue }
                val c = v.coerceIn(-50f, 50f)
                val x = gridL + (i.toFloat() / (n - 1).coerceAtLeast(1)) * gridW
                val y = (gridT + gridH / 2f) - (c / 50f) * (gridH * 0.42f)
                val p = Offset(x, y)
                val pr = prev
                if (pr != null) {
                    val col = if (abs(c) <= 3f) Green else Color(0xFFFFA03A)
                    drawLine(col, pr, p, strokeWidth = 3f)
                }
                prev = p
            }
            prev?.let { drawCircle(accent, radius = 4f, center = it) }
        }

        // note label
        val label = if (hasSignal && note.isNotBlank() && note != "--") { if (note.any { it.isDigit() }) note else "$note$octave" } else "—"
        // draw simple text via native canvas
        drawContext.canvas.nativeCanvas.apply {
            val paint = android.graphics.Paint().apply { isAntiAlias = true; color = android.graphics.Color.argb(255, (accent.red*255).toInt(), (accent.green*255).toInt(), (accent.blue*255).toInt()); textSize = 44f; typeface = android.graphics.Typeface.create(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD) }
            drawText(label, gridL + 8f, gridT + 42f, paint)
            val sub = android.graphics.Paint().apply { isAntiAlias = true; color = android.graphics.Color.argb(210, 170,175,185); textSize = 28f }
            val msg = if (hasSignal) String.format(java.util.Locale.US, "%.1f Hz  %+.1f ct", hz, cents) else "Нет сигнала — сыграйте ноту"
            drawText(msg, gridL + 8f, gridT + 72f, sub)
        }

        // --- divider + diamond ---
        val divY = topH
        drawLine(Color(0xFF5A5F69), Offset(10f, divY), Offset(w - 10f, divY), strokeWidth = 2f)
        val scaleW = w * 0.60f
        for (c in -50..50 step 10) {
            val x = midX + (c / 50f) * (scaleW * 0.5f)
            drawLine(if (c == 0) Color(0xFFE0E2E8) else Color(0xFF6A6F79), Offset(x, divY - 5f), Offset(x, divY + 5f), strokeWidth = 1.5f)
        }
        val dx = midX + ((if (hasSignal) cents.toFloat() else 0f).coerceIn(-50f,50f) / 50f) * (scaleW * 0.5f)
        val dr = 22f
        val diamond = androidx.compose.ui.graphics.Path().apply {
            moveTo(dx, divY - dr); lineTo(dx + dr, divY); lineTo(dx, divY + dr); lineTo(dx - dr, divY); close()
        }
        drawPath(diamond, accent)
        drawPath(diamond, Color.White.copy(alpha = 0.7f), style = androidx.compose.ui.graphics.drawscope.Stroke(width = 2f))
        drawContext.canvas.nativeCanvas.apply {
            val p = android.graphics.Paint().apply { isAntiAlias = true; color = android.graphics.Color.argb(255,20,20,22); textSize = 22f; textAlign = android.graphics.Paint.Align.CENTER; typeface = android.graphics.Typeface.create(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD) }
            val txt = if (hasSignal) String.format(java.util.Locale.US, "%+.0f", cents) else "--"
            drawText(txt, dx, divY + 7f, p)
        }

        // --- headstock (fixed proportions, centered) ---
        val headTop = divY + 18f
        val headH = h - headTop - 10f
        val headCx = w * 0.50f
        val headCy = headTop + headH * 0.52f
        val bodyW = 52f * density   // ~120dp total width
        val bodyHh = 72f * density  // ~190dp total height
        val wood1 = Color(0xFF5A1E1E)
        val wood2 = Color(0xFF2A1010)
        val woodEdge = Color(0xFF8A5A3A)
        val isBass = instrumentId == "bass4" || instrumentId == "bass5"
        val isUke = instrumentId == "ukulele"
        val fourInline = isBass || isUke
        val bodyRect = androidx.compose.ui.geometry.Rect(headCx - bodyW/2f, headCy - bodyHh/2f, headCx + bodyW/2f, headCy + bodyHh/2f)
        if (fourInline) {
            drawRoundRect(brush = androidx.compose.ui.graphics.Brush.verticalGradient(listOf(wood1, wood2)), topLeft = bodyRect.topLeft, size = bodyRect.size, cornerRadius = androidx.compose.ui.geometry.CornerRadius(18f,18f))
            drawRoundRect(color = woodEdge, topLeft = bodyRect.topLeft, size = bodyRect.size, cornerRadius = androidx.compose.ui.geometry.CornerRadius(18f,18f), style = androidx.compose.ui.graphics.drawscope.Stroke(width = 3f))
        } else {
            val path = androidx.compose.ui.graphics.Path().apply {
                moveTo(headCx - bodyW*0.35f, headCy - bodyHh*0.5f)
                lineTo(headCx + bodyW*0.35f, headCy - bodyHh*0.5f)
                lineTo(headCx + bodyW*0.55f, headCy - bodyHh*0.15f)
                lineTo(headCx + bodyW*0.45f, headCy + bodyHh*0.5f)
                lineTo(headCx - bodyW*0.45f, headCy + bodyHh*0.5f)
                lineTo(headCx - bodyW*0.55f, headCy - bodyHh*0.15f)
                close()
            }
            drawPath(path, wood1)
            drawPath(path, woodEdge, style = androidx.compose.ui.graphics.drawscope.Stroke(width = 3f))
        }
        // nut
        val nutW = bodyW * 0.60f
        val nutY = headCy + bodyHh * 0.36f
        drawRoundRect(Color(0xFFE6E1D2), topLeft = Offset(headCx - nutW/2f, nutY), size = Size(nutW, 8f), cornerRadius = androidx.compose.ui.geometry.CornerRadius(2f,2f))

        val nStrings = if (strings.isNotEmpty()) strings.size else 6
        data class Peg(val px: Float, val py: Float, val sidx: Int, val left: Boolean)
        val pegs = mutableListOf<Peg>()
        if (!fourInline) {
            val leftIdx = listOf(2,1,0)
            val rightIdx = listOf(3,4,5)
            for (i in 0..2) {
                val y = headCy - bodyHh*0.28f + i*(bodyHh*0.28f)
                pegs.add(Peg(headCx - bodyW*0.65f, y, leftIdx[i].coerceAtMost(nStrings-1), true))
                pegs.add(Peg(headCx + bodyW*0.65f, y, rightIdx[i].coerceAtMost(nStrings-1), false))
            }
        } else {
            val leftCount = (nStrings + 1) / 2
            val rightCount = nStrings - leftCount
            for (i in 0 until leftCount) {
                val sidx = leftCount - 1 - i
                val y = if (leftCount == 1) headCy else headCy - bodyHh*0.30f + i*(bodyHh*0.60f / (leftCount-1).coerceAtLeast(1))
                pegs.add(Peg(headCx - bodyW*0.65f, y, sidx, true))
            }
            for (i in 0 until rightCount) {
                val sidx = leftCount + i
                val y = if (rightCount == 1) headCy else headCy - bodyHh*0.30f + i*(bodyHh*0.60f / (rightCount-1).coerceAtLeast(1))
                pegs.add(Peg(headCx + bodyW*0.65f, y, sidx, false))
            }
        }
        for (p in pegs) {
            if (p.sidx < 0 || p.sidx >= nStrings) continue
            val isActive = p.sidx == activeStringIndex
            val nutX = headCx - nutW/2f + (nutW * (p.sidx + 1).toFloat() / (nStrings + 1).toFloat())
            val stringCol = if (isActive) Color(0xFFB4EBFF) else Color(0xFFAAA08C).copy(alpha = 0.6f)
            drawLine(stringCol, Offset(nutX, nutY), Offset(p.px, p.py), strokeWidth = if (isActive) 3.5f else 1.5f)
            if (isActive) drawLine(Color(0xFF78D2FF).copy(alpha = 0.25f), Offset(nutX, nutY), Offset(p.px, p.py), strokeWidth = 10f)
            // peg
            drawCircle(if (isActive) Color(0xFFDCEBFF) else Color(0xFFBEB9AF), radius = 9f, center = Offset(p.px, p.py))
            drawCircle(Color(0xFF50463C), radius = 9f, center = Offset(p.px, p.py), style = androidx.compose.ui.graphics.drawscope.Stroke(width = 2f))
        }
        // note badges drawn via native canvas so we can show letters
        drawContext.canvas.nativeCanvas.apply {
            val paintBg = android.graphics.Paint().apply { isAntiAlias = true }
            val paintTxt = android.graphics.Paint().apply { isAntiAlias = true; textAlign = android.graphics.Paint.Align.CENTER; textSize = 26f; typeface = android.graphics.Typeface.create(android.graphics.Typeface.DEFAULT, android.graphics.Typeface.BOLD) }
            for (p in pegs) {
                if (p.sidx < 0 || p.sidx >= nStrings) continue
                val isActive = p.sidx == activeStringIndex
                val bx = p.px + if (p.left) -34f else 34f
                val by = p.py
                paintBg.color = if (isActive) android.graphics.Color.argb(255,245,245,248) else android.graphics.Color.argb(220,55,58,65)
                drawCircle(bx, by, 20f, paintBg)
                paintBg.style = android.graphics.Paint.Style.STROKE; paintBg.strokeWidth = if (isActive) 3f else 1.5f
                paintBg.color = if (isActive) android.graphics.Color.argb(255, (accent.red*255).toInt(), (accent.green*255).toInt(), (accent.blue*255).toInt()) else android.graphics.Color.argb(200,90,95,105)
                drawCircle(bx, by, 20f, paintBg)
                paintBg.style = android.graphics.Paint.Style.FILL
                paintTxt.color = if (isActive) android.graphics.Color.argb(255,25,25,28) else android.graphics.Color.argb(230,230,232,236)
                val name = strings.getOrNull(p.sidx)?.name ?: "?"
                drawText(name, bx, by + 9f, paintTxt)
            }
        }
    }
}

@Composable
private fun TunerStringButtons(strings: List<TunerStringInfo>, activeIndex: Int, inTune: Boolean, onSelect: (Int) -> Unit, onAuto: () -> Unit) {
    if (strings.isEmpty()) return
    Column {
        Text("Струны", color = TextSub, fontSize = 12.sp)
        Spacer(Modifier.height(6.dp))
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            strings.forEachIndexed { idx, s ->
                val active = idx == activeIndex
                val btnColor = when { active && inTune -> Green; active -> Color(0xFFC88A2A); else -> Card1 }
                Button(onClick = { onSelect(idx) }, modifier = Modifier.weight(1f).heightIn(min = 44.dp), shape = ChipShape,
                    colors = ButtonDefaults.buttonColors(containerColor = btnColor), contentPadding = PaddingValues(horizontal = 4.dp, vertical = 6.dp)) {
                    Text(s.name, color = if (active) Color.White else TextMain, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
                }
            }
        }
        Spacer(Modifier.height(4.dp))
        TextButton(onClick = onAuto) { Text("Авто-определение струны", color = Cyan) }
    }
}

@Composable
fun TunerMetronomeScreen(
    tuner: TunerState,
    metronome: MetronomeState,
    onSetMetro: (Boolean?, Int?, Int?, Float?) -> Unit,
    onTap: () -> Unit,
    onTunerInstrument: (String) -> Unit = {},
    onTunerPreset: (String) -> Unit = {},
    onTunerAuto: (Boolean) -> Unit = {},
    onTunerSelectString: (Int) -> Unit = {},
) {
    var bpm by remember(metronome.bpm) { mutableStateOf(metronome.bpm.toFloat()) }
    var beats by remember(metronome.beatsPerBar) { mutableStateOf(metronome.beatsPerBar.coerceIn(1, 12)) }
    var vol by remember(metronome.volume) { mutableStateOf(metronome.volume.coerceIn(0f, 1f)) }
    val metroOn = metronome.enabled
    val hasSignal = tuner.signalDetected || (tuner.hz > 0.1 && tuner.note.isNotBlank() && tuner.note != "--")
    val inTune = hasSignal && abs(tuner.cents) <= 3.0
    val beatPulse = remember { mutableIntStateOf(0) }
    LaunchedEffect(metroOn, bpm, beats) {
        var b = 0
        while (metroOn) { b = (b % beats.coerceAtLeast(1)) + 1; beatPulse.intValue = b; val ms = (60000f / bpm.coerceIn(40f,240f)).toLong().coerceAtLeast(100L); delay(ms) }
        beatPulse.intValue = 0
    }

    data class Inst(val id: String, val label: String)
    data class Preset(val id: String, val label: String, val inst: String)
    val instruments = listOf(Inst("electric","Гитара"), Inst("acoustic","Акустика"), Inst("bass4","Бас 4"), Inst("bass5","Бас 5"), Inst("ukulele","Укулеле"), Inst("chromatic","Хромат"))
    val presets = listOf(
        Preset("guitar_standard","Standard","electric"), Preset("guitar_drop_d","Drop D","electric"), Preset("guitar_d_standard","D Standard","electric"), Preset("guitar_half_down","Eb Standard","electric"), Preset("guitar_open_g","Open G","electric"),
        Preset("acoustic_standard","Standard","acoustic"), Preset("acoustic_drop_d","Drop D","acoustic"), Preset("acoustic_dadgad","DADGAD","acoustic"),
        Preset("bass4_standard","Standard","bass4"), Preset("bass4_drop_d","Drop D","bass4"),
        Preset("bass5_standard","Standard","bass5"),
        Preset("ukulele_standard","Standard","ukulele"),
        Preset("chromatic","Chromatic","chromatic"),
    )
    var selectedInstrument by remember { mutableStateOf("electric") }
    val presetOptions = presets.filter { it.inst == selectedInstrument }
    var selectedPreset by remember(selectedInstrument) { mutableStateOf(presetOptions.firstOrNull()?.id ?: "guitar_standard") }

    // Local cents history (client-side) to avoid heavy WS payloads and reduce recomposition cost.
    val history = remember { mutableStateListOf<Float>() }
    LaunchedEffect(tuner.cents, tuner.signalDetected, tuner.hz, tuner.active) {
        val v = if (tuner.active && hasSignal) tuner.cents.toFloat().coerceIn(-50f, 50f) else -1000f
        history.add(v)
        while (history.size > 64) history.removeAt(0)
    }

    LazyColumn(Modifier.fillMaxSize().padding(12.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        item { Text("Тюнер и Метроном", color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold) }
        item {
            Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(12.dp)) {
                // Controls (compact, right side conceptually; on phone we put above canvas)
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    SmallSelect("Инструмент", instruments.firstOrNull { it.id == selectedInstrument }?.label ?: selectedInstrument, instruments.map { it.label }, { label ->
                        val id = instruments.firstOrNull { it.label == label }?.id ?: "electric"
                        selectedInstrument = id
                        val p = presets.firstOrNull { it.inst == id }?.id ?: "guitar_standard"
                        selectedPreset = p
                        onTunerInstrument(id); onTunerPreset(p)
                    }, Modifier.weight(1f))
                    SmallSelect("Строй", presets.firstOrNull { it.id == selectedPreset }?.label ?: selectedPreset, presetOptions.map { it.label }, { label ->
                        val id = presetOptions.firstOrNull { it.label == label }?.id ?: selectedPreset
                        selectedPreset = id
                        onTunerPreset(id)
                    }, Modifier.weight(1f))
                }
                Spacer(Modifier.height(8.dp))
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    ToggleChip(if (tuner.autoMode) "Авто" else "Ручной", tuner.autoMode, { onTunerAuto(!tuner.autoMode) }, Modifier.width(130.dp), activeColor = Green)
                    Spacer(Modifier.weight(1f))
                    Text(if (inTune) "В строю" else if (hasSignal) "Слушаю..." else "Нет сигнала", color = if (inTune) Green else TextSub, fontSize = 12.sp)
                }
                Spacer(Modifier.height(8.dp))

                // Isolated canvas (recomposes when tuner/history change, not whole app)
                TunerCanvasFastTune(
                    note = (tuner.noteName.ifBlank { tuner.note }).ifBlank { "--" },
                    octave = tuner.octave,
                    hz = tuner.hz,
                    cents = tuner.cents,
                    targetHz = tuner.targetHz,
                    hasSignal = hasSignal,
                    inTune = inTune,
                    activeStringIndex = tuner.activeStringIndex,
                    autoMode = tuner.autoMode,
                    instrumentId = selectedInstrument,
                    strings = tuner.strings,
                    history = history.toList(),
                    onSelectString = { idx -> onTunerAuto(false); onTunerSelectString(idx) },
                )

                // String selection is done by tapping round note badges on the headstock canvas.
            }
        }
        item {
            Column(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(16.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text("Метроном", color = TextMain, fontSize = 16.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
                    ToggleChip(if (metroOn) "Вкл" else "Выкл", metroOn, { onSetMetro(!metroOn, null, null, null) }, Modifier.width(120.dp), activeColor = Green)
                }
                Spacer(Modifier.height(8.dp))
                Text("${bpm.roundToInt()} BPM", color = TextMain, fontSize = 36.sp, fontWeight = FontWeight.Bold)
                Slider(value = bpm, onValueChange = { bpm = it; onSetMetro(null, it.roundToInt(), null, null) }, valueRange = 40f..240f,
                    colors = SliderDefaults.colors(thumbColor = Cyan, activeTrackColor = Blue, inactiveTrackColor = Stroke), modifier = Modifier.heightIn(min = MinTouch))
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    Button(onClick = onTap, modifier = Modifier.size(96.dp), shape = CircleShape, colors = ButtonDefaults.buttonColors(containerColor = Blue)) { Text("TAP", fontWeight = FontWeight.Bold, color = Color.White) }
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text("Размер такта", color = TextSub, fontSize = 12.sp)
                        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            listOf(4 to "4/4", 3 to "3/4", 6 to "6/8").forEach { (b, label) -> ToggleChip(label, beats == b, { beats = b; onSetMetro(null, null, b, null) }, Modifier.weight(1f), activeColor = Cyan) }
                        }
                    }
                }
                Spacer(Modifier.height(8.dp))
                Text("Громкость клика: ${(vol * 100).roundToInt()}%", color = TextSub, fontSize = 12.sp)
                Slider(value = vol, onValueChange = { vol = it; onSetMetro(null, null, null, it) }, valueRange = 0f..1f,
                    colors = SliderDefaults.colors(thumbColor = Cyan, activeTrackColor = Blue, inactiveTrackColor = Stroke), modifier = Modifier.heightIn(min = MinTouch))
                Spacer(Modifier.height(8.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    val total = beats.coerceAtLeast(1)
                    for (i in 1..total) {
                        val active = metroOn && beatPulse.intValue == i
                        Box(Modifier.size(18.dp).background(if (active) Green else Stroke, CircleShape).border(1.dp, if (active) Green else Stroke, CircleShape))
                    }
                }
            }
        }
    }
}
@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun PresetSheet(state: EngineState, onDismiss: () -> Unit, onLoad: (String) -> Unit, onToggleFav: (String) -> Unit) {
    val sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)
    var q by remember { mutableStateOf("") }
    var favOnly by remember { mutableStateOf(false) }
    var selInstrument by remember { mutableStateOf<String?>(null) }
    var selType by remember { mutableStateOf<String?>(null) }
    var selCharacter by remember { mutableStateOf<String?>(null) }
    var selAmp by remember { mutableStateOf<String?>(null) }
    var selGenre by remember { mutableStateOf<String?>(null) }
    var selAuthor by remember { mutableStateOf<String?>(null) }
    fun tagsOf(get: (PresetItem)->List<String>): List<String> = state.presets.flatMap(get).filter { it.isNotBlank() }.distinct().sorted()
    val instruments = remember(state.presets) { tagsOf { it.instrument } }
    val types = remember(state.presets) { tagsOf { it.type } }
    val characters = remember(state.presets) { tagsOf { it.character } }
    val amps = remember(state.presets) { tagsOf { it.amp } }
    val genres = remember(state.presets) { tagsOf { it.genre } }
    val authors = remember(state.presets) { tagsOf { it.author } }
    val filtered = remember(state.presets, q, favOnly, selInstrument, selType, selCharacter, selAmp, selGenre, selAuthor) {
        val qq = q.trim().lowercase()
        state.presets.filter { p ->
            (!favOnly || p.favorite) && (qq.isEmpty() || p.name.lowercase().contains(qq) || p.path.lowercase().contains(qq)) &&
            (selInstrument == null || p.instrument.contains(selInstrument)) && (selType == null || p.type.contains(selType)) &&
            (selCharacter == null || p.character.contains(selCharacter)) && (selAmp == null || p.amp.contains(selAmp)) &&
            (selGenre == null || p.genre.contains(selGenre)) && (selAuthor == null || p.author.contains(selAuthor))
        }
    }
    ModalBottomSheet(onDismissRequest = onDismiss, sheetState = sheetState, containerColor = Card1) {
        Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp)) {
            Text("Пресеты", color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold)
            Text("${filtered.size} из ${state.presets.size}", color = TextSub, fontSize = 12.sp)
            Spacer(Modifier.height(8.dp))
            OutlinedTextField(value = q, onValueChange = { q = it }, label = { Text("Поиск") }, singleLine = true, modifier = Modifier.fillMaxWidth())
            Spacer(Modifier.height(8.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                FilterChip(selected = favOnly, onClick = { favOnly = !favOnly }, label = { Text("Только избранное") })
                TextButton(onClick = { q=""; favOnly=false; selInstrument=null; selType=null; selCharacter=null; selAmp=null; selGenre=null; selAuthor=null }) { Text("Сброс", color = Cyan) }
            }
            Spacer(Modifier.height(6.dp))
            CategoryChips("Источник", instruments, selInstrument) { selInstrument = it }
            CategoryChips("Типы эффектов", types, selType) { selType = it }
            CategoryChips("Характер", characters, selCharacter) { selCharacter = it }
            CategoryChips("Усилители", amps, selAmp) { selAmp = it }
            CategoryChips("Жанры", genres, selGenre) { selGenre = it }
            CategoryChips("Исполнители", authors, selAuthor) { selAuthor = it }
            Spacer(Modifier.height(8.dp))
            LazyColumn(Modifier.fillMaxWidth().heightIn(max = 420.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                if (filtered.isEmpty()) item { EmptyCard("Ничего не найдено.") }
                else items(filtered, key = { it.path.ifEmpty { it.name } }) { p ->
                    Row(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, if (p.current) Cyan else Stroke, CardShape).clickable { onLoad(p.path) }.padding(12.dp), verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text(p.name, color = TextMain, fontSize = 14.sp, fontWeight = if (p.current) FontWeight.Bold else FontWeight.Normal, maxLines = 2, overflow = TextOverflow.Ellipsis)
                            val tags = (p.instrument + p.type + p.character).take(3).joinToString(" • ")
                            if (tags.isNotEmpty()) Text(tags, color = TextSub, fontSize = 11.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        }
                        IconButton(onClick = { onToggleFav(p.path) }, modifier = Modifier.size(MinTouch)) { Icon(if (p.favorite) Icons.Default.Star else Icons.Default.StarBorder, contentDescription = "fav", tint = if (p.favorite) Color(0xFFFFD166) else TextSub) }
                    }
                }
                item { Spacer(Modifier.height(24.dp)) }
            }
        }
    }
}

@Composable
fun CategoryChips(title: String, options: List<String>, selected: String?, onSelect: (String?) -> Unit) {
    if (options.isEmpty()) return
    Text(title, color = TextSub, fontSize = 11.sp)
    Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(vertical = 4.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        FilterChip(selected = selected == null, onClick = { onSelect(null) }, label = { Text("Все") })
        options.forEach { opt -> FilterChip(selected = selected == opt, onClick = { onSelect(if (selected == opt) null else opt) }, label = { Text(opt, maxLines = 1) }) }
    }
}

@Composable
fun ConnectDialog(host: String, portText: String, connected: Boolean,
                  transport: String, btName: String,
                  onHost: (String) -> Unit, onPort: (String) -> Unit,
                  onTransport: (String) -> Unit, onBtName: (String) -> Unit,
                  onDismiss: () -> Unit, onConnect: () -> Unit, onDisconnect: () -> Unit) {
    AlertDialog(onDismissRequest = onDismiss, containerColor = Card1, title = { Text("Подключение к ПК", color = TextMain) }, text = {
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Text("Режим транспорта", color = TextSub, fontSize = 12.sp)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                listOf("Wi-Fi LAN", "Bluetooth").forEach { v -> FilterChip(selected = transport == v, onClick = { onTransport(v) }, label = { Text(v) }, modifier = Modifier.heightIn(min = MinTouch)) }
            }
            if (transport == "Bluetooth") {
                Text("Bluetooth RFCOMM / SPP (RG01), только управление (аудио по BT не передаётся).", color = TextSub, fontSize = 12.sp)
                OutlinedTextField(value = btName, onValueChange = onBtName, label = { Text("Имя ПК (paired)") }, singleLine = true, modifier = Modifier.fillMaxWidth())
            } else {
                Text("LAN / RG01 WS 8071. Для локального IP сокет привязывается к Wi-Fi.", color = TextSub, fontSize = 12.sp)
                OutlinedTextField(value = host, onValueChange = onHost, label = { Text("IP / хост ПК") }, singleLine = true, modifier = Modifier.fillMaxWidth())
                OutlinedTextField(value = portText, onValueChange = onPort, label = { Text("Порт") }, singleLine = true, modifier = Modifier.fillMaxWidth())
            }
            if (connected) Text("Статус: подключено ($transport)", color = Green) else Text("Статус: нет связи", color = Red)
        }
    }, confirmButton = {
        Button(onClick = onConnect, modifier = Modifier.heightIn(min = MinTouch), colors = ButtonDefaults.buttonColors(containerColor = Blue)) { Text("Подключить", color = Color.White) }
    }, dismissButton = {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            if (connected) TextButton(onClick = onDisconnect, modifier = Modifier.heightIn(min = MinTouch)) { Text("Отключить", color = Red) }
            TextButton(onClick = onDismiss, modifier = Modifier.heightIn(min = MinTouch)) { Text("Закрыть", color = TextSub) }
        }
    })
}

@Composable
fun EmptyCard(text: String) {
    Box(Modifier.fillMaxWidth().background(Card2, CardShape).border(1.dp, Stroke, CardShape).padding(16.dp)) {
        Text(text, color = TextSub, fontSize = 13.sp)
    }
}














