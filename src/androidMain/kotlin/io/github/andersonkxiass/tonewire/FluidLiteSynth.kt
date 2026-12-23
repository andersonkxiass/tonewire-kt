// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * FluidLite, the SoundFont synth tonewire plays on Android (and the one the iPhone runs):
 * FluidSynth without GLib.
 *
 * Make one, hand it to [PlaybackEngine.create], load SoundFonts into it. Once an engine
 * plays it, FluidLite is touched only by the audio thread - it is not thread-safe - so
 * notes go through the engine ([PlaybackEngine.send], [PlaybackEngine.schedule]) and
 * never to the synth directly. Loading and the room settings briefly hold the audio
 * thread off: the engine renders silence meanwhile and plays the MIDI that arrived after.
 *
 * Everything it plays comes out on strip 0. Close it after every engine playing it.
 */
class FluidLiteSynth private constructor(handle: Long) : AutoCloseable {

    private var handle: Long = handle

    internal val pointer: Long
        get() = handle.takeIf { it != 0L } ?: throw IllegalStateException("synth is closed")

    /**
     * Load a SoundFont on top of those loaded; FluidLite searches the newest first. With a
     * [bank] and [program], a program change to that pair selects from this font even if
     * an older one has the same preset - how an instrument fetched on its own answers for
     * its program. Returns false if it would not load.
     */
    fun load(path: String, bank: Int = -1, program: Int = -1): Boolean =
        TonewireJni.fluidliteLoad(pointer, path, bank, program) >= 0

    /** FluidLite's output gain (synth.gain); FluidLite starts at 0.2. */
    fun setGain(gain: Float) = TonewireJni.fluidliteSetGain(pointer, gain)

    fun setReverb(roomSize: Double, damping: Double, width: Double, level: Double) =
        TonewireJni.fluidliteSetReverb(pointer, roomSize, damping, width, level)

    fun setChorus(on: Boolean) = TonewireJni.fluidliteSetChorus(pointer, on)

    /** Voices sounding at the last block. */
    val activeVoices: Int get() = TonewireJni.fluidliteActiveVoices(pointer)

    /** MIDI dropped because a load held the synth while too much of it arrived. */
    val droppedMessages: Int get() = TonewireJni.fluidliteDropped(pointer)

    override fun close() {
        val h = handle
        if (h == 0L) return
        handle = 0L
        TonewireJni.fluidliteDestroy(h)
    }

    companion object {
        /** A synth at [sampleRate]; the engine playing it must run at the same rate. */
        fun create(sampleRate: Double = 48_000.0, polyphony: Int = 128): FluidLiteSynth {
            if (!TonewireJni.loaded) throw PlaybackException("libtonewire.so did not load")
            val h = TonewireJni.fluidliteCreate(sampleRate, polyphony)
            if (h == 0L) throw PlaybackException("FluidLite could not be created")
            return FluidLiteSynth(h)
        }
    }
}
