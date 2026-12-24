package com.rigphone.protocol

import com.google.gson.JsonObject

data class PresetItem(
    val name: String = "",
    val path: String = "",
    val current: Boolean = false,
    val favorite: Boolean = false,
    val instrument: List<String> = emptyList(),
    val type: List<String> = emptyList(),
    val character: List<String> = emptyList(),
    val amp: List<String> = emptyList(),
    val genre: List<String> = emptyList(),
    val author: List<String> = emptyList(),
)

data class ModuleItem(
    val name: String = "",
    val slotIndex: Int = 0,
    val bypass: Boolean = false,
    val enabled: Boolean = true,
    val paramIdMin: Int = -1,
    val paramIdMax: Int = -1,
)

data class ParamItem(
    val id: Int = 0,
    val title: String = "",
    val value: Double = 0.0,
    val valueString: String = "",
    val unitId: Int = 0,
    val master: Boolean = false,
)

data class TunerStringInfo(
    val name: String = "",
    val targetHz: Double = 0.0,
    val midi: Int = 0,
)

data class TunerState(
    val active: Boolean = false,
    val note: String = "--",
    val octave: Int = 0,
    val cents: Double = 0.0,
    val hz: Double = 0.0,
    val signalDetected: Boolean = false,
    val locked: Boolean = false,
    val autoMode: Boolean = true,
    val confidence: Double = 0.0,
    val rmsDb: Double = -100.0,
    val targetHz: Double = 0.0,
    val noteName: String = "",
    val activeStringIndex: Int = -1,
    val strings: List<TunerStringInfo> = emptyList(),
    val centsHistory: List<Double> = emptyList(),
)

data class MetronomeState(
    val enabled: Boolean = false,
    val bpm: Int = 120,
    val beatsPerBar: Int = 4,
    val volume: Float = 0.5f,
)

data class TelemetryState(
    val rttMs: Double = 0.0,
    val jitterMs: Double = 0.0,
    val packetLossPct: Double = 0.0,
    val bitrateKbps: Double = 0.0,
    val routeMode: String = "Idle",
)

data class EngineState(
    val presetName: String = "",
    val presetPath: String = "",
    val presets: List<PresetItem> = emptyList(),
    val modules: List<ModuleItem> = emptyList(),
    val inputDb: Double = -80.0,
    val outputDb: Double = -80.0,
    val clipping: Boolean = false,
    val inputGainDb: Double = 0.0,
    val outputGainDb: Double = 0.0,
    val gate: Boolean = false,
    val bypass: Boolean = false,
    val limiter: Boolean = false,
    val inputMode: String = "Stereo",
    val tuner: TunerState = TunerState(),
    val metronome: MetronomeState = MetronomeState(),
    val telemetry: TelemetryState = TelemetryState(),
    val audioRunning: Boolean = false,
)

object ModelsParser {
    private fun JsonObject.str(key: String, def: String = "") = this.get(key)?.takeIf { !it.isJsonNull }?.asString ?: def
    private fun JsonObject.dbl(key: String, def: Double = 0.0) = this.get(key)?.takeIf { !it.isJsonNull }?.asDouble ?: def
    private fun JsonObject.bool(key: String, def: Boolean = false) = this.get(key)?.takeIf { !it.isJsonNull }?.asBoolean ?: def
    private fun JsonObject.int(key: String, def: Int = 0) = this.get(key)?.takeIf { !it.isJsonNull }?.asInt ?: def
    private fun JsonObject.strList(key: String): List<String> = try {
        this.getAsJsonArray(key)?.mapNotNull { if (it.isJsonNull) null else it.asString } ?: emptyList()
    } catch (_: Exception) { emptyList() }

    fun parsePreset(o: JsonObject): PresetItem {
        fun listOfKeys(full: String, compact: String): List<String> {
            val a = o.strList(full)
            return if (a.isNotEmpty()) a else o.strList(compact)
        }
        return PresetItem(
            name = o.str("name"), path = o.str("path"), current = o.bool("current"), favorite = o.bool("favorite"),
            instrument = listOfKeys("instrument", "i"),
            type = listOfKeys("type", "t"),
            character = listOfKeys("character", "c"),
            amp = listOfKeys("amp", "a"),
            genre = listOfKeys("genre", "g"),
            author = listOfKeys("author", "u"),
        )
    }

    fun parseModule(o: JsonObject) = ModuleItem(
        name = o.str("name"), slotIndex = o.int("slot_index"), bypass = o.bool("bypass"),
        enabled = o.bool("enabled", !o.bool("bypass")), paramIdMin = o.int("param_id_min", -1), paramIdMax = o.int("param_id_max", -1),
    )

    fun parseParam(o: JsonObject) = ParamItem(
        id = o.int("id"), title = o.str("title"), value = o.dbl("value"),
        valueString = o.str("value_string"), unitId = o.int("unit_id"), master = o.bool("master"),
    )

    fun parseEngineState(v: JsonObject): EngineState {
        val preset = v.getAsJsonObject("preset") ?: JsonObject()
        val tuner = v.getAsJsonObject("tuner_state") ?: JsonObject()
        val met = v.getAsJsonObject("metronome") ?: JsonObject()
        val tel = v.getAsJsonObject("telemetry") ?: JsonObject()
        val presets = try { v.getAsJsonArray("presets")?.map { parsePreset(it.asJsonObject) } ?: emptyList() } catch (_: Exception) { emptyList() }
        val modules = try { v.getAsJsonArray("modules")?.map { parseModule(it.asJsonObject) } ?: emptyList() } catch (_: Exception) { emptyList() }
        val tunerStrings = try {
            tuner.getAsJsonArray("strings")?.map {
                val o = it.asJsonObject
                TunerStringInfo(o.str("name"), o.dbl("targetHz"), o.int("midi"))
            } ?: emptyList()
        } catch (_: Exception) { emptyList() }
        val tunerHist = try {
            tuner.getAsJsonArray("centsHistory")?.mapNotNull { e ->
                if (e == null || e.isJsonNull) null else e.asDouble
            } ?: emptyList()
        } catch (_: Exception) { emptyList() }
        val note = tuner.str("note", "--")
        val noteName = tuner.str("noteName", note)
        val hz = tuner.dbl("hz")
        val signalDetected = if (tuner.has("signalDetected")) tuner.bool("signalDetected") else (hz > 0.1 && note.isNotBlank() && note != "--")
        return EngineState(
            presetName = preset.str("name"), presetPath = preset.str("path"),
            presets = presets, modules = modules,
            inputDb = v.dbl("inputDb", v.dbl("input_level_db", -80.0)),
            outputDb = v.dbl("outputDb", v.dbl("output_level_db", -80.0)),
            clipping = v.bool("clipping"),
            inputGainDb = v.dbl("input_gain_db"), outputGainDb = v.dbl("output_gain_db"),
            gate = v.bool("gate"), bypass = v.bool("bypass"), limiter = v.bool("limiter"),
            inputMode = v.str("input_mode", "Stereo"),
            tuner = TunerState(
                active = tuner.bool("active"),
                note = if (noteName.isNotBlank()) noteName else note,
                octave = tuner.int("octave"),
                cents = tuner.dbl("cents"),
                hz = hz,
                signalDetected = signalDetected,
                locked = tuner.bool("locked"),
                autoMode = tuner.bool("autoMode", true),
                confidence = tuner.dbl("confidence"),
                rmsDb = tuner.dbl("rmsDb", -100.0),
                targetHz = tuner.dbl("targetHz"),
                noteName = if (noteName.isNotBlank()) noteName else note,
                activeStringIndex = tuner.int("activeStringIndex", -1),
                strings = tunerStrings,
                centsHistory = tunerHist,
            ),
            metronome = MetronomeState(met.bool("enabled"), met.int("bpm", 120), met.int("beatsPerBar", 4), met.dbl("volume", 0.5).toFloat()),
            telemetry = TelemetryState(tel.dbl("rttMs"), tel.dbl("jitterMs"), tel.dbl("packetLossPct"), tel.dbl("bitrateKbps"), tel.str("routeMode", "Idle")),
            audioRunning = v.bool("audio_running"),
        )
    }
}
