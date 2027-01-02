// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * A built-in effect, or a chain of them, run over buffers on the calling thread with no
 * device involved: to export a recording, for tools, and for tests. The same C that runs
 * live.
 *
 * It keeps its state between calls, so a long recording goes through in blocks of any
 * size. Two things are the caller's: the output is [latencyFrames] late, and a reverb or a
 * delay rings on after the input ends. For both, feed silence after the last block.
 *
 * Not thread-safe; use it from one thread and [close] it.
 */
expect class OfflineEffect : AutoCloseable {

    /** Frames the output lags the input by: what a look-ahead costs. */
    val latencyFrames: Int

    /** [index] is the effect's own or, for a chain, what [EffectChain.param] gives. */
    fun setParam(index: Int, value: Float)

    /** Runs [left] and [right] (the same length) through the effect, in place. */
    fun process(left: FloatArray, right: FloatArray)

    /** Runs the first [frames] samples of [left] and [right], in place: for a buffer larger than the block. */
    fun process(left: FloatArray, right: FloatArray, frames: Int)

    /** Drops delay lines and envelopes, keeping the settings. */
    fun reset()

    override fun close()

    companion object {
        /** Whether the native engine loaded on this platform. */
        val isAvailable: Boolean

        fun create(effect: BuiltInEffect, sampleRate: Double): OfflineEffect

        fun create(chain: EffectChain, sampleRate: Double): OfflineEffect
    }
}
