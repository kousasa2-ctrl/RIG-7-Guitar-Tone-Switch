
package com.rigphone.net

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothSocket
import android.content.Context
import android.os.Build
import com.rigphone.protocol.*
import com.rigphone.util.RigLog
import com.google.gson.JsonObject
import java.io.InputStream
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.LinkedHashMap

/**
 * Bluetooth Classic RFCOMM / SPP control client (RG01 framing, same protocol as Wi-Fi 8071).
 * Audio is NOT transported over BT.
 */
class RigBtClient(private val context: Context) {
    companion object {
        val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")
        @Volatile var AUTO_BT: Boolean = false
    }

    private val running = AtomicBoolean(false)
    private var socket: BluetoothSocket? = null
    private var worker: Thread? = null
    @Volatile private var lastHost: String = ""

    var onState: ((EngineState) -> Unit)? = null
    var onConnected: ((Boolean) -> Unit)? = null
    var onParams: ((List<ParamItem>) -> Unit)? = null

    // preset paging accumulators (same as Wi-Fi client)
    private val presetAccum = LinkedHashMap<String, PresetItem>()
    private val requestedPresetOffsets = mutableSetOf<Int>()
    @Volatile private var lastPresetList: List<PresetItem> = emptyList()
    @Volatile private var lastParams: List<ParamItem> = emptyList()
    @Volatile private var lastPresets: List<PresetItem> = emptyList()
    @Volatile private var lastModules: List<ModuleItem> = emptyList()

    private fun adapter(): BluetoothAdapter? {
        val mgr = context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        return mgr?.adapter ?: BluetoothAdapter.getDefaultAdapter()
    }

    @SuppressLint("MissingPermission")
    fun listPairedDevices(): List<BluetoothDevice> {
        val a = adapter() ?: return emptyList()
        return try { a.bondedDevices?.toList() ?: emptyList() } catch (t: Throwable) {
            RigLog.e("BT: listPairedDevices failed: ${t.message}", t)
            emptyList()
        }
    }

    @SuppressLint("MissingPermission")
    fun logPairedDevices() {
        val a = adapter()
        if (a == null) { RigLog.w("BT: adapter unavailable (no Bluetooth support)"); return }
        RigLog.i("BT: adapter enabled=${a.isEnabled} name=${safeName(a)} addr=${safeAddr(a)}")
        val bonded = listPairedDevices()
        RigLog.i("BT: paired devices count=${bonded.size}")
        for (d in bonded) {
            RigLog.i("BT: paired name='${d.name}' addr=${d.address} type=${d.type} bond=${d.bondState} uuids=${d.uuids?.joinToString { it.uuid.toString() } ?: "<none>"}")
        }
    }

    @SuppressLint("MissingPermission")
    private fun safeName(a: BluetoothAdapter): String = try { a.name ?: "?" } catch (_: Throwable) { "?" }
    @SuppressLint("MissingPermission")
    private fun safeAddr(a: BluetoothAdapter): String = try { a.address ?: "?" } catch (_: Throwable) { "?" }

    @SuppressLint("MissingPermission")
    fun connectToPairedName(nameHint: String = "") {
        val a = adapter()
        if (a == null) { RigLog.w("BT: connect failed - adapter unavailable"); return }
        if (!a.isEnabled) { RigLog.w("BT: connect failed - Bluetooth is disabled"); return }
        val bonded = listPairedDevices()
        RigLog.i("BT: connect request hint='$nameHint' paired=${bonded.map { it.name to it.address }}")
        val target = bonded.firstOrNull { nameHint.isNotEmpty() && (it.name ?: "").equals(nameHint, ignoreCase = true) }
            ?: bonded.firstOrNull { nameHint.isNotEmpty() && (it.name ?: "").contains(nameHint, ignoreCase = true) }
            ?: bonded.firstOrNull { (it.name ?: "").equals("DESKTOP-B5FELII", ignoreCase = true) }
            ?: bonded.firstOrNull { (it.name ?: "").contains("DESKTOP", true) || (it.name ?: "").contains("Rig", true) || (it.name ?: "").contains("PC", true) }
            ?: bonded.firstOrNull()
        if (target == null) {
            RigLog.w("BT: no paired device found. Pair PC in Windows/Android Bluetooth settings first.")
            onConnected?.invoke(false)
            return
        }
        connectToDevice(target)
    }

    @SuppressLint("MissingPermission")
    fun connectToDevice(device: BluetoothDevice) {
        close()
        RigLog.i("BT: connecting to name='${device.name}' addr=${device.address} uuid=$SPP_UUID")
        running.set(true)
        worker = Thread({
            try {
                try { adapter()?.cancelDiscovery() } catch (_: Throwable) {}
                val sock = try {
                    device.createRfcommSocketToServiceRecord(SPP_UUID)
                } catch (t: Throwable) {
                    RigLog.w("BT: createRfcommSocketToServiceRecord failed, trying insecure: ${t.message}")
                    device.createInsecureRfcommSocketToServiceRecord(SPP_UUID)
                }
                socket = sock
                RigLog.i("BT: RFCOMM socket created, calling connect()...")
                sock.connect()
                lastHost = device.name ?: device.address
                RigLog.i("BT: RFCOMM CONNECTED to '${device.name}' ${device.address}")
                onConnected?.invoke(true)
                send(RigProtocol.engineState())
                send(RigProtocol.presetList(0, 200))
                send(RigProtocol.paramList())
                readLoop(sock)
            } catch (t: Throwable) {
                RigLog.e("BT: connect/read failed: ${t.message}", t)
                onConnected?.invoke(false)
            } finally {
                running.set(false)
                try { socket?.close() } catch (_: Throwable) {}
                socket = null
                RigLog.i("BT: client thread ended")
            }
        }, "rig-bt-client")
        worker?.start()
    }

    @Volatile private var lastTxErrorAt: Long = 0L
    fun send(json: String) {
        val s = socket ?: run {
            val now = System.currentTimeMillis()
            if (now - lastTxErrorAt > 3000) { lastTxErrorAt = now; RigLog.w("BT: TX skipped (not connected) op=${extractOp(json)}") }
            return
        }
        try {
            val frame = rg01Pack(json.toByteArray(Charsets.UTF_8))
            synchronized(this) {
                s.outputStream.write(frame)
                s.outputStream.flush()
            }
            RigLog.d("BT: TX op=${extractOp(json)} bytes=${frame.size}")
        } catch (t: Throwable) {
            val now = System.currentTimeMillis()
            if (now - lastTxErrorAt > 3000) { lastTxErrorAt = now; RigLog.e("BT: TX failed op=${extractOp(json)} err=${t.message}", t) }
            try { s.close() } catch (_: Throwable) {}
            if (socket === s) { socket = null; running.set(false) }
        }
    }

    private fun readLoop(sock: BluetoothSocket) {
        val input = sock.inputStream
        val buf = ByteArray(8192)
        val acc = java.io.ByteArrayOutputStream()
        while (running.get()) {
            val n = try { input.read(buf) } catch (t: Throwable) {
                if (running.get()) RigLog.e("BT: read error: ${t.message}", t)
                break
            }
            if (n <= 0) { RigLog.w("BT: read EOF n=$n"); break }
            acc.write(buf, 0, n)
            drainFrames(acc)
        }
        RigLog.i("BT: readLoop ended running=${running.get()}")
        onConnected?.invoke(false)
    }

    private fun drainFrames(acc: java.io.ByteArrayOutputStream) {
        while (true) {
            val bytes = acc.toByteArray()
            if (bytes.size < 8) return
            if (!(bytes[0] == 'R'.code.toByte() && bytes[1] == 'G'.code.toByte() && bytes[2] == '0'.code.toByte() && bytes[3] == '1'.code.toByte())) {
                // try to resync: drop until 'R'
                var idx = 1
                while (idx < bytes.size && bytes[idx] != 'R'.code.toByte()) idx++
                val remain = bytes.copyOfRange(idx, bytes.size)
                acc.reset(); acc.write(remain)
                return
            }
            val payloadLen = (bytes[4].toInt() and 0xFF) or ((bytes[5].toInt() and 0xFF) shl 8) or ((bytes[6].toInt() and 0xFF) shl 16) or ((bytes[7].toInt() and 0xFF) shl 24)
            val total = 8 + payloadLen
            if (payloadLen < 0 || payloadLen > 4 * 1024 * 1024) { acc.reset(); return }
            if (bytes.size < total) return
            val json = String(bytes, 8, payloadLen, Charsets.UTF_8)
            val remain = bytes.copyOfRange(total, bytes.size)
            acc.reset(); acc.write(remain)
            handleControl(json, "bt(${payloadLen})")
        }
    }

    private fun rg01Pack(payload: ByteArray): ByteArray {
        val out = ByteArray(8 + payload.size)
        out[0] = 'R'.code.toByte(); out[1] = 'G'.code.toByte(); out[2] = '0'.code.toByte(); out[3] = '1'.code.toByte()
        val n = payload.size
        out[4] = (n and 0xFF).toByte()
        out[5] = ((n shr 8) and 0xFF).toByte()
        out[6] = ((n shr 16) and 0xFF).toByte()
        out[7] = ((n shr 24) and 0xFF).toByte()
        System.arraycopy(payload, 0, out, 8, payload.size)
        return out
    }

    private fun extractOp(json: String): String = try { RigProtocol.parse(json)?.get("op")?.asString ?: "?" } catch (_: Throwable) { "?" }

    private fun handleControl(text: String, transport: String) {
        val obj = RigProtocol.parse(text)
        if (obj == null) { RigLog.w("BT RX unparseable transport=$transport len=${text.length} head=${text.take(120)}"); return }
        val type = obj.get("type")?.asString ?: "?"
        if (type == "state") {
            val v = obj.getAsJsonObject("data") ?: JsonObject()
            val st = mergeState(ModelsParser.parseEngineState(v))
            logState(st, "state-push-bt")
            onState?.invoke(st)
        } else if (type == "rep") {
            val orig = RigProtocol.origOp(obj)
            val v = RigProtocol.value(obj)
            RigLog.i("BT RX rep orig_op=$orig keys=${v.keySet().take(10)}")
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
                    for (p in parsedPage) {
                        val key = if (p.path.isNotEmpty()) p.path else p.name
                        if (!presetAccum.containsKey(key)) presetAccum[key] = p
                    }
                    lastPresetList = presetAccum.values.toList()
                    accumulated = lastPresetList.size
                }
                val catsSummary = if (cats != null) cats.keySet().joinToString(",") { k -> "$k=${cats.getAsJsonArray(k)?.size() ?: 0}" } else "<none>"
                RigLog.i("BT preset.list: pageOffset=$offset pageSize=${parsedPage.size} accumulated=$accumulated total=$total hasMore=$hasMore categories=[$catKeys] cats=[$catsSummary]")
                if (hasMore) {
                    val next = offset + parsedPage.size
                    val shouldRequest = synchronized(presetAccum) { requestedPresetOffsets.add(next) }
                    if (shouldRequest) { send(RigProtocol.presetList(next, 200)) }
                } else {
                    RigLog.i("BT preset.list: COMPLETE unique=${lastPresetList.size} total=$total")
                }
                onState?.invoke(mergeState(EngineState(presets = lastPresetList)))
            }
            if (orig == "param.list") {
                val paramsArr = v.getAsJsonArray("params")
                val parsed = try { paramsArr?.map { ModelsParser.parseParam(it.asJsonObject) } ?: emptyList() } catch (_: Throwable) { emptyList() }
                lastParams = parsed
                RigLog.i("BT param.list: count=${paramsArr?.size() ?: 0}")
            }
            if (v.size() > 0 && (v.has("preset") || v.has("modules") || v.has("inputDb") || v.has("presets") || v.has("params"))) {
                val st = mergeState(ModelsParser.parseEngineState(v))
                logState(st, "rep-bt:$orig")
                onState?.invoke(st)
            }
        } else {
            RigLog.d("BT RX type=$type transport=$transport len=${text.length}")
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
        RigLog.i("BT engine.state($source) preset='${st.presetName}' presets=${st.presets.size} modules=${st.modules.size} inDb=${"%.1f".format(st.inputDb)} outDb=${"%.1f".format(st.outputDb)} mode=${st.inputMode} gainIn=${st.inputGainDb} gainOut=${st.outputGainDb}")
        RigLog.i("BT telemetry($source) rttMs=${t.rttMs} jitterMs=${t.jitterMs} packetLossPct=${t.packetLossPct} bitrateKbps=${t.bitrateKbps} routeMode=${t.routeMode}")
    }

    fun close() {
        RigLog.i("BT: close()")
        running.set(false)
        try { socket?.close() } catch (_: Throwable) {}
        socket = null
    }
}
