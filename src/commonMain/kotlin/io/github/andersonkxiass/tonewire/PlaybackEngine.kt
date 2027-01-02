// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * Score playback: a synth pulled by the platform's output device through a mixer, with
 * a sample-accurate event queue. The Kotlin face of `native/tonewire_audio.c`, the same C
 * on every platform.
 *
 * What is declared here is what every platform offers. Making one is per platform, since
 * the synth is: on the JVM `PlaybackEngine.create(FluidSynthRef, ...)`, on Android
 * `PlaybackEngine.create(FluidLiteSynth, ...)`. Over recordings, with a [TrackPlayer], it
 * is the same everywhere. The JVM adds plugin hosting and offline rendering on top.
 *
 * **Strips.** One per MIDI channel ([channels] of them), plus, where plugins exist, a pool
 * their extra output buses are drawn from: [strips] counts both. Each has gain, pan, mute,
 * solo, [insertSlots] inserts and a meter; [MASTER] addresses the master bus.
 *
 * **Threads.** Audio is rendered in C on the device's thread and never enters Kotlin.
 * Every call here is control-side and takes effect at the start of the next block.
 */
expect class PlaybackEngine : AutoCloseable {
    val channels: Int
    val strips: Int
    val sampleRate: Double
    val isRunning: Boolean

    /** Opens the default output and starts rendering. No-op if already running. */
    fun start()

    /** Stops rendering and releases the device. The engine can be started again. */
    fun stop()

    fun setGain(strip: Int, value: Float)

    /** -1 left .. 1 right. Unity at centre: panning attenuates the far side only. */
    fun setPan(strip: Int, value: Float)
    fun setMuted(strip: Int, muted: Boolean)

    /** While any strip is soloed, only soloed strips sound. */
    fun setSoloed(strip: Int, soloed: Boolean)

    var masterGain: Float

    /** A strip's peak since the meters were last cleared. */
    fun peak(strip: Int): Float
    val masterPeak: Float
    fun clearMeters()

    /** The output's latency: measured where the platform says, otherwise estimated from the block size. Null until known. */
    val latencyMillis: Double?

    /** Blocks the engine could not fill. */
    val xruns: Int

    /**
     * Queues [count] events: [messages] (see [MidiEvent]) at [times], absolute sample
     * positions in non-decreasing order. Returns how many were accepted.
     */
    fun schedule(times: LongArray, messages: IntArray, count: Int = times.size): Int

    /**
     * Plays [count] [messages] now: applied in order at the top of the next block. How a
     * key pressed reaches a synth that only the audio thread may touch. Returns how many
     * were accepted.
     */
    fun send(messages: IntArray, count: Int = messages.size): Int

    /** Plays one message now; false when the queue is full. */
    fun send(message: Int): Boolean

    /** Drops every queued event. Notes already sounding keep sounding. */
    fun clearScheduled()

    /** Frames rendered since the engine was made: the clock [schedule] counts in. */
    val samplePosition: Long

    /** Events applied after their sample because they were queued too late. */
    val lateEvents: Long

    /** Puts a built-in effect in [slot] of [strip] (or [MASTER]), or clears it with null. */
    fun setInsert(strip: Int, slot: Int, effect: BuiltInEffect?): Boolean

    /** Puts a whole [chain] in [slot]; its knobs are [setInsertParam] at [EffectChain.param]. */
    fun setInsert(strip: Int, slot: Int, chain: EffectChain): Boolean
    fun setInsertParam(strip: Int, slot: Int, param: Int, value: Float): Boolean

    /**
     * Releases every note instrument plugins hold, on [channel] or all (-1). The synth is
     * not told: send it [MidiEvent.allNotesOff].
     */
    fun allNotesOff(channel: Int = -1)

    /** Stops the device and frees the engine. The synth is the caller's to free, after this. */
    override fun close()

    companion object {
        /** The master bus, where a strip index is asked for. */
        val MASTER: Int

        /** The most channels an engine can be made with. */
        val MAX_CHANNELS: Int

        /** Whether the native engine loaded on this platform. */
        val isAvailable: Boolean

        /** Insert slots on every strip and on the master bus. */
        val insertSlots: Int

        /**
         * An engine playing [player]'s recordings, at its rate and with a channel per
         * track. A player has one engine at a time.
         *
         * @param blockCapacity the most frames rendered at once; larger bursts are split.
         */
        fun create(player: TrackPlayer, blockCapacity: Int = 1024): PlaybackEngine
    }
}
