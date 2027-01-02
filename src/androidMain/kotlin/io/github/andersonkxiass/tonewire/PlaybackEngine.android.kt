// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * The engine on Android: libtonewire.so, with Oboe for output and a [FluidLiteSynth] as
 * its source. See the common declaration for what each call does.
 */
actual class PlaybackEngine private constructor(
    private var handle: Long,
    actual val channels: Int,
    actual val sampleRate: Double,
    /** The synth or player, kept so that it outlives the engine that plays it. */
    @Suppress("unused") private val source: Any,
) : AutoCloseable {

    private val engine: Long
        get() = handle.takeIf { it != 0L } ?: throw IllegalStateException("engine is closed")

    actual val strips: Int = TonewireJni.engineStripCount(engine)

    private var running = false
    actual val isRunning: Boolean get() = running

    actual fun start() {
        if (running) return
        if (TonewireJni.engineStart(engine) != 0) throw PlaybackException("the output stream would not open")
        running = true
    }

    actual fun stop() {
        if (!running) return
        TonewireJni.engineStop(engine)
        running = false
    }

    actual fun setGain(strip: Int, value: Float) = TonewireJni.engineSetGain(engine, strip, value)
    actual fun setPan(strip: Int, value: Float) = TonewireJni.engineSetPan(engine, strip, value)
    actual fun setMuted(strip: Int, muted: Boolean) = TonewireJni.engineSetMuted(engine, strip, muted)
    actual fun setSoloed(strip: Int, soloed: Boolean) = TonewireJni.engineSetSoloed(engine, strip, soloed)

    actual var masterGain: Float
        get() = TonewireJni.engineMasterGain(engine)
        set(value) = TonewireJni.engineSetMasterGain(engine, value)

    actual fun peak(strip: Int): Float = TonewireJni.enginePeak(engine, strip)
    actual val masterPeak: Float get() = TonewireJni.engineMasterPeak(engine)
    actual fun clearMeters() = TonewireJni.engineClearMeters(engine)

    /** Oboe's own measurement once the stream has a timestamp; an estimate before that. */
    actual val latencyMillis: Double? get() = TonewireJni.engineLatencyMs(engine).takeIf { it > 0.0 }
    actual val xruns: Int get() = TonewireJni.engineXruns(engine)

    actual fun schedule(times: LongArray, messages: IntArray, count: Int): Int {
        require(count in 0..minOf(times.size, messages.size)) { "count $count exceeds the arrays" }
        if (count == 0) return 0
        return TonewireJni.engineSchedule(engine, times, messages, count)
    }

    actual fun send(messages: IntArray, count: Int): Int {
        require(count in 0..messages.size) { "count $count exceeds the array" }
        if (count == 0) return 0
        return TonewireJni.engineSend(engine, messages, count)
    }

    actual fun send(message: Int): Boolean = send(intArrayOf(message), 1) == 1

    actual fun clearScheduled() = TonewireJni.engineClearEvents(engine)
    actual val samplePosition: Long get() = TonewireJni.engineSamplePosition(engine)
    actual val lateEvents: Long get() = TonewireJni.engineLateEvents(engine)

    actual fun setInsert(strip: Int, slot: Int, effect: BuiltInEffect?): Boolean =
        TonewireJni.engineSetInsert(engine, strip, slot, effect?.code ?: 0) == 0

    actual fun setInsert(strip: Int, slot: Int, chain: EffectChain): Boolean {
        val settings = chain.settings
        return TonewireJni.engineSetInsertChain(
            engine, strip, slot, chain.types,
            IntArray(settings.size) { settings[it].first },
            FloatArray(settings.size) { settings[it].second },
        ) == 0
    }

    actual fun setInsertParam(strip: Int, slot: Int, param: Int, value: Float): Boolean =
        TonewireJni.engineSetInsertParam(engine, strip, slot, param, value) == 0

    actual fun allNotesOff(channel: Int) {
        TonewireJni.engineAllNotesOff(engine, channel)
    }

    actual override fun close() {
        val h = handle
        if (h == 0L) return
        handle = 0L
        running = false
        TonewireJni.engineDestroy(h)
    }

    actual companion object {
        actual const val MASTER = -1
        actual const val MAX_CHANNELS = 32
        actual val isAvailable: Boolean get() = TonewireJni.loaded
        actual val insertSlots: Int get() = if (TonewireJni.loaded) TonewireJni.engineInsertSlots() else 0

        /**
         * An engine playing [synth]. FluidLite is one stereo source, so [channels] is 1 by
         * default: strip 0 carries everything it plays, whatever MIDI channel. Run it at
         * the synth's sample rate; Oboe converts to the hardware's.
         *
         * @param blockCapacity the most frames rendered at once; larger bursts are split.
         */
        fun create(
            synth: FluidLiteSynth,
            channels: Int = 1,
            sampleRate: Double = 48_000.0,
            blockCapacity: Int = 1024,
        ): PlaybackEngine {
            if (!TonewireJni.loaded) throw PlaybackException("libtonewire.so did not load")
            require(channels in 1..MAX_CHANNELS) { "channels must be 1..$MAX_CHANNELS" }
            val h = TonewireJni.engineCreateFluidLite(synth.pointer, channels, blockCapacity, sampleRate)
            if (h == 0L) throw PlaybackException("the engine could not be created")
            return PlaybackEngine(h, channels, sampleRate, synth)
        }

        actual fun create(player: TrackPlayer, blockCapacity: Int): PlaybackEngine {
            require(blockCapacity > 0) { "blockCapacity must be positive" }
            val h = TonewireJni.tracksCreateEngine(player.pointer, blockCapacity)
            if (h == 0L) throw PlaybackException("the engine could not be created: is another playing this player?")
            return PlaybackEngine(h, player.tracks, player.sampleRate, player)
        }
    }
}
