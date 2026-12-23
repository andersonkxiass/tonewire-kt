// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/*
 * The playback engine's vocabulary, the same on every platform: what an event is, where a
 * plugin sits, what goes wrong. The engine itself is per platform (on the JVM,
 * PlaybackEngine over JNA).
 */

/**
 * Packs the MIDI messages [PlaybackEngine.schedule] takes: type, channel and two data
 * bytes in one Int, high byte first. The engine carries only these five; everything else
 * a synth understands is set on it directly.
 */
object MidiEvent {
    const val NOTE_OFF = 0
    const val NOTE_ON = 1
    const val CONTROL_CHANGE = 2
    const val PITCH_BEND = 3
    const val ALL_NOTES_OFF = 4

    fun noteOn(channel: Int, key: Int, velocity: Int): Int = pack(NOTE_ON, channel, key, velocity)
    fun noteOff(channel: Int, key: Int): Int = pack(NOTE_OFF, channel, key, 0)
    fun controlChange(channel: Int, controller: Int, value: Int): Int = pack(CONTROL_CHANGE, channel, controller, value)

    /** [value] is 14-bit, 0 .. 16383, with 8192 at rest. */
    fun pitchBend(channel: Int, value: Int): Int {
        val v = value.coerceIn(0, 16383)
        return pack(PITCH_BEND, channel, v and 0x7F, v shr 7)
    }

    fun allNotesOff(channel: Int): Int = pack(ALL_NOTES_OFF, channel, 0, 0)

    fun typeOf(message: Int): Int = (message ushr 24) and 0xFF
    fun channelOf(message: Int): Int = (message ushr 16) and 0xFF

    private fun pack(type: Int, channel: Int, data1: Int, data2: Int): Int =
        (type shl 24) or ((channel and 0xFF) shl 16) or ((data1 and 0xFF) shl 8) or (data2 and 0xFF)
}

/** Where a hosted plugin sits in the engine, for the calls that reach the plugin itself. */
sealed interface PluginSlot {
    /** An insert: [strip] is a strip index or [PlaybackEngine.MASTER]. */
    data class Insert(val strip: Int, val slot: Int) : PluginSlot

    /** The instrument standing in for the synth on MIDI [channel]. */
    data class Instrument(val channel: Int) : PluginSlot
}

/**
 * How a plugin running in its own process is doing. [alive] false means its process has
 * gone: its strip is silent until the plugin is put back. [lateBlocks] counts blocks it
 * did not return in time, each of which was heard as silence.
 */
data class PluginHealth(val alive: Boolean, val lateBlocks: Long, val pid: Int)

class PlaybackException(message: String) : Exception(message)

/** A VST3 plugin found on this machine. [id] carries the `vst3:` prefix the engine expects. */
data class Vst3PluginInfo(val id: String, val name: String, val vendor: String, val isInstrument: Boolean)
