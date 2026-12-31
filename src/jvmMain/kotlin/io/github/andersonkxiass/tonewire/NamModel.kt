// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer
import java.io.File

/**
 * A Neural Amp Modeler model run offline, outside any audio device: for rendering,
 * measuring what a model costs, and testing. Live playing goes through
 * [LiveStream.loadSlot] instead, where the same code runs inside the audio callback.
 *
 * Not thread-safe; one thread at a time.
 */
class NamModel private constructor(private val lib: NamLib, private var handle: Pointer?) : AutoCloseable {

    val expectedRate: Double? get() = handle?.let { lib.tonewire_nam_expected_rate(it) }?.takeIf { it > 0 }
    val rateMatches: Boolean get() = handle?.let { lib.tonewire_nam_rate_ok(it) != 0 } ?: false
    val isImpulseResponse: Boolean get() = handle?.let { lib.tonewire_nam_is_impulse_response(it) != 0 } ?: false

    /** Gain to -18 dBFS typical output, as NAM's plugin normalizes; 1 when unknown. */
    val normalizingGain: Float get() = handle?.let { lib.tonewire_nam_normalizing_gain(it) } ?: 1f

    /** Processes the first [count] samples of [samples] in place. */
    /**
     * For a slimmable capture (an A2 file carries a Lite and a Full model): 0 the smallest
     * .. 1 the largest. False if this capture has only one size.
     */
    fun setSize(size: Double): Boolean = handle?.let { lib.tonewire_nam_set_size(it, size) != 0 } ?: false

    fun process(samples: FloatArray, count: Int = samples.size) {
        val h = handle ?: return
        lib.tonewire_nam_process(h, samples, count.coerceAtMost(samples.size))
    }

    override fun close() {
        handle?.let(lib::tonewire_nam_free)
        handle = null
    }

    companion object {
        /** @throws ModelLoadException when NAM refuses the file. */
        fun load(file: File, sampleRate: Double = 48000.0, maxFrames: Int = 4096): NamModel {
            val lib = lib ?: throw ModelLoadException("audio engine not available on this platform")
            val error = ByteArray(512)
            val handle = lib.tonewire_nam_load(file.absolutePath, sampleRate, maxFrames, error, error.size)
                ?: throw ModelLoadException(Native.toString(error, "UTF-8").ifBlank { "could not load ${file.name}" })
            return NamModel(lib, handle)
        }

        private val lib: NamLib? by lazy {
            NativeBundle.engineLibrary()?.let { Native.load(it.absolutePath, NamLib::class.java) }
        }
    }
}

/** JNA mirror of `tonewire_nam.h`. */
@Suppress("FunctionName")
internal interface NamLib : Library {
    fun tonewire_nam_load(path: String, sampleRate: Double, maxFrames: Int, error: ByteArray, capacity: Int): Pointer?
    fun tonewire_nam_free(model: Pointer)
    fun tonewire_nam_process(model: Pointer, samples: FloatArray, frames: Int)
    fun tonewire_nam_expected_rate(model: Pointer): Double
    fun tonewire_nam_rate_ok(model: Pointer): Int
    fun tonewire_nam_is_impulse_response(model: Pointer): Int
    fun tonewire_nam_normalizing_gain(model: Pointer): Float
    fun tonewire_nam_set_size(model: Pointer, size: Double): Int
}
