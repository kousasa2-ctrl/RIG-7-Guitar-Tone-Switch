package com.rigphone.protocol

import com.google.gson.Gson
import com.google.gson.JsonObject
import com.google.gson.JsonParser

/**
 * RG01 protocol helpers (synchronized with rig pk RigCommandBus / RigNetBridge).
 * Control transport: WebSocket text/binary frames carrying RG01 JSON envelope.
 */
object RigProtocol {
    val gson: Gson = Gson()

    fun cmd(op: String, data: Map<String, Any?> = emptyMap()): String {
        val root = JsonObject()
        root.addProperty("type", "cmd")
        root.addProperty("op", op)
        root.addProperty("ts", 0)
        root.add("data", gson.toJsonTree(data))
        return gson.toJson(root)
    }

    fun parse(json: String): JsonObject? = try {
        JsonParser.parseString(json).asJsonObject
    } catch (_: Exception) { null }

    fun isRep(obj: JsonObject): Boolean = obj.get("type")?.asString == "rep"
    fun isStatePush(obj: JsonObject): Boolean = obj.get("type")?.asString == "state"
    fun data(obj: JsonObject): JsonObject = obj.getAsJsonObject("data") ?: JsonObject()
    fun value(obj: JsonObject): JsonObject = data(obj).getAsJsonObject("value") ?: JsonObject()
    fun origOp(obj: JsonObject): String = data(obj).get("orig_op")?.asString ?: ""

    // --- command builders ---
    fun presetList(offset: Int = 0, limit: Int = 200) = cmd("preset.list", mapOf("offset" to offset, "limit" to limit))
    fun presetLoad(path: String) = cmd("preset.load", mapOf("path" to path))
    fun presetNext() = cmd("preset.next")
    fun presetPrev() = cmd("preset.prev")
    fun presetToggleFavorite(path: String = "") = cmd("preset.toggle_favorite", if (path.isEmpty()) emptyMap() else mapOf("path" to path))

    fun paramList() = cmd("param.list")
    fun paramSet(id: Int, value: Double) = cmd("param.set", mapOf("id" to id, "value" to value))
    fun engineState() = cmd("engine.state")

    fun setToggle(name: String, on: Boolean? = null, value: String = ""): String {
        val d = mutableMapOf<String, Any?>("toggle" to name, "value" to value)
        if (on != null) d["on"] = on
        return cmd("engine.set_toggle", d)
    }
    fun setInputGainDb(db: Double) = cmd("engine.set_toggle", mapOf("toggle" to "input_gain_db", "db" to db))
    fun setOutputGainDb(db: Double) = cmd("engine.set_toggle", mapOf("toggle" to "output_gain_db", "db" to db))
    fun setInputMode(mode: String) = cmd("engine.set_toggle", mapOf("toggle" to "input_mode", "value" to mode))

    fun vguitarNoteOn(stringIdx: Int, fret: Int, midiPitch: Int, velocity: Float = 0.85f) =
        cmd("vguitar.note_on", mapOf("stringIdx" to stringIdx, "fret" to fret, "midiPitch" to midiPitch, "velocity" to velocity))
    fun vguitarNoteOff(stringIdx: Int) = cmd("vguitar.note_off", mapOf("stringIdx" to stringIdx))
    fun vguitarAllOff() = cmd("vguitar.all_off")

    fun metronomeSet(enabled: Boolean? = null, bpm: Int? = null, beatsPerBar: Int? = null, volume: Float? = null): String {
        val d = mutableMapOf<String, Any?>()
        if (enabled != null) d["enabled"] = enabled
        if (bpm != null) d["bpm"] = bpm
        if (beatsPerBar != null) d["beatsPerBar"] = beatsPerBar
        if (volume != null) d["volume"] = volume
        return cmd("metronome.set", d)
    }
    fun metronomeTap() = cmd("metronome.tap")

    fun tunerSetInstrument(instrument: String) = cmd("tuner.set_instrument", mapOf("instrument" to instrument))
    fun tunerSetTuning(presetId: String) = cmd("tuner.set_tuning", mapOf("presetId" to presetId))
    fun tunerSetAuto(auto: Boolean) = cmd("tuner.set_auto", mapOf("auto" to auto))
    fun tunerSelectString(stringIndex: Int) = cmd("tuner.select_string", mapOf("stringIndex" to stringIndex))
}
