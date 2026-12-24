package com.rigphone

import com.google.gson.JsonParser
import com.rigphone.protocol.ModelsParser
import com.rigphone.protocol.RigProtocol
import org.junit.Assert.*
import org.junit.Test

class ProtocolTest {

    @Test
    fun presetListCommand() {
        val json = RigProtocol.presetList()
        val obj = JsonParser.parseString(json).asJsonObject
        assertEquals("cmd", obj.get("type").asString)
        assertEquals("preset.list", obj.get("op").asString)
    }

    @Test
    fun vguitarNoteOnCommand() {
        val json = RigProtocol.vguitarNoteOn(2, 5, 69, 0.8f)
        val obj = JsonParser.parseString(json).asJsonObject
        assertEquals("vguitar.note_on", obj.get("op").asString)
        val d = obj.getAsJsonObject("data")
        assertEquals(2, d.get("stringIdx").asInt)
        assertEquals(5, d.get("fret").asInt)
        assertEquals(69, d.get("midiPitch").asInt)
        assertEquals(0.8f, d.get("velocity").asFloat, 0.001f)
    }

    @Test
    fun metronomeSetCommand() {
        val json = RigProtocol.metronomeSet(enabled = true, bpm = 120, beatsPerBar = 4, volume = 0.5f)
        val d = JsonParser.parseString(json).asJsonObject.getAsJsonObject("data")
        assertTrue(d.get("enabled").asBoolean)
        assertEquals(120, d.get("bpm").asInt)
        assertEquals(4, d.get("beatsPerBar").asInt)
    }

    @Test
    fun engineStateMapping() {
        val payload = """
        {
          "preset": {"name":"Crunch","path":"C:/p.ngrr","favorite":true},
          "presets":[{"name":"Crunch","path":"C:/p.ngrr","current":true,"favorite":true,
            "instrument":["Guitar"],"type":["Distortion"],"character":["Distorted"],"amp":["Lead 800"],"genre":["Rock"],"author":["ACE"]}],
          "modules":[{"name":"Skreamer","slot_index":0,"bypass":false,"enabled":true,"param_id_min":0,"param_id_max":10}],
          "inputDb":-12.0,"outputDb":-6.0,"clipping":false,
          "input_gain_db":-3.0,"output_gain_db":1.0,"gate":true,"bypass":false,"limiter":true,"input_mode":"Stereo",
          "tuner_state":{"active":true,"note":"A","octave":4,"cents":2.5,"hz":440.5},
          "metronome":{"enabled":true,"bpm":100,"beatsPerBar":3,"volume":0.7},
          "telemetry":{"rttMs":5.0,"jitterMs":1.0,"packetLossPct":0.0,"bitrateKbps":256.0,"routeMode":"LAN Direct"},
          "audio_running":true
        }
        """.trimIndent()
        val v = JsonParser.parseString(payload).asJsonObject
        val st = ModelsParser.parseEngineState(v)
        assertEquals("Crunch", st.presetName)
        assertTrue(st.presets[0].favorite)
        assertEquals(listOf("Lead 800"), st.presets[0].amp)
        assertEquals(listOf("Rock"), st.presets[0].genre)
        assertEquals("Skreamer", st.modules[0].name)
        assertTrue(st.modules[0].enabled)
        assertEquals(-12.0, st.inputDb, 0.001)
        assertEquals("A", st.tuner.note)
        assertEquals(100, st.metronome.bpm)
        assertEquals("LAN Direct", st.telemetry.routeMode)
        assertTrue(st.audioRunning)
    }

    @Test
    fun presetFavoriteToggleCommand() {
        val json = RigProtocol.presetToggleFavorite("C:/p.ngrr")
        val obj = JsonParser.parseString(json).asJsonObject
        assertEquals("preset.toggle_favorite", obj.get("op").asString)
        assertEquals("C:/p.ngrr", obj.getAsJsonObject("data").get("path").asString)
    }
}
