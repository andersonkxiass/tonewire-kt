// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer

/**
 * The engine's built-in effects: the Kotlin face of `native/tonewire_effects.h`. [code] and
 * the parameter indices must match the C enums.
 */
enum class BuiltInEffect(val code: Int, val paramCount: Int) {
    REVERB(1, 4),
    DELAY(2, 4),
    /** A noise gate: see [GateParam]. */
    GATE(3, 2),
    /** Gain into an oversampled asymmetric soft clipper, then a tone control: see [DriveParam]. */
    OVERDRIVE(4, 3);

    companion object {
        fun of(code: Int): BuiltInEffect? = entries.firstOrNull { it.code == code }
    }
}

/** The effect code a hosted CLAP plugin reports as its type. */
const val CLAP_EFFECT_CODE = 100

object ReverbParam {
    /** 0 dry .. 1 wet. */
    const val MIX = 0
    /** 0 small .. 1 cavernous. */
    const val ROOM_SIZE = 1
    /** 0 bright .. 1 dark. */
    const val DAMPING = 2
    /** 0 mono .. 1 wide. */
    const val WIDTH = 3
}

object DelayParam {
    /** 0 dry .. 1 wet. */
    const val MIX = 0
    /** 1 .. 2000. */
    const val TIME_MS = 1
    /** 0 .. 0.95. */
    const val FEEDBACK = 2
    /** 0 .. 1, how far the right side lags: repeats that drift across the image. */
    const val SPREAD = 3
}

object GateParam {
    /** -90 .. 0 dBFS. Opens above, closes 6 dB below. */
    const val THRESHOLD_DB = 0
    /** 5 .. 1000 ms: how long the tail takes to fade once it closes. */
    const val RELEASE_MS = 1
}

object DriveParam {
    /** 0 .. 1: 6 to 45 dB into the clipper. */
    const val GAIN = 0
    /** 0 dark .. 1 bright. */
    const val TONE = 1
    /** 0 .. 1: -24 to +6 dB out. */
    const val LEVEL = 2
}

/** Where a pedal sits in the live chain. */
enum class PedalPosition {
    /** Before the amp, on the mono guitar signal: gates, drives, compressors. */
    PRE,
    /** After the cabinet, in stereo: delays, reverbs. */
    POST,
}

/** One parameter of a hosted plugin. [id] is what [LiveStream.setPedalParam] takes. */
data class PluginParam(val id: Int, val name: String, val min: Double, val max: Double, val default: Double)

class PedalLoadException(message: String) : Exception(message)

/**
 * A built-in effect run over buffers on the calling thread, with no device involved: for
 * tests, and for tools that render offline. The same C that runs in the live chain.
 *
 * Not thread-safe; use it from one thread and [close] it.
 */
class OfflineEffect private constructor(private val lib: TonewireEffectsLib, private var handle: Pointer?) : AutoCloseable {

    fun setParam(index: Int, value: Float) {
        handle?.let { lib.tonewire_effect_set_param(it, index, value) }
    }

    /** Runs [left] and [right] (the same length) through the effect, in place. */
    fun process(left: FloatArray, right: FloatArray) {
        require(left.size == right.size) { "left and right differ in length" }
        process(left, right, left.size)
    }

    /** Runs the first [frames] samples of [left] and [right], in place: for a buffer larger than the block. */
    fun process(left: FloatArray, right: FloatArray, frames: Int) {
        require(frames in 0..minOf(left.size, right.size)) { "frames $frames exceeds the buffers" }
        val h = handle ?: return
        if (frames > 0) lib.tonewire_effect_process(h, left, right, frames)
    }

    /** Drops delay lines and envelopes, keeping the settings. */
    fun reset() {
        handle?.let { lib.tonewire_effect_reset(it) }
    }

    override fun close() {
        val h = handle ?: return
        handle = null
        lib.tonewire_effect_destroy(h)
    }

    companion object {
        /** False where the engine library is not built (anything but macOS today). */
        val isAvailable: Boolean get() = effectsLib != null

        fun create(effect: BuiltInEffect, sampleRate: Double): OfflineEffect {
            val lib = effectsLib ?: throw IllegalStateException("tonewire engine library is not available")
            val handle = lib.tonewire_effect_create(effect.code, sampleRate)
                ?: throw IllegalArgumentException("could not create $effect at $sampleRate Hz")
            return OfflineEffect(lib, handle)
        }
    }
}

/** A CLAP plugin found on this machine. [id] is what [LiveStream.setPedalPlugin] takes. */
data class ClapPluginInfo(val id: String, val name: String, val vendor: String, val isInstrument: Boolean)

/**
 * The CLAP plugins installed here: the standard locations (`~/Library/Audio/Plug-Ins/CLAP`,
 * `/Library/Audio/Plug-Ins/CLAP`) and one extra folder of your choice.
 */
object ClapPlugins {

    /**
     * Also look in [directory] (null clears it), for scanning and for loading. Where a
     * plugin you are building lands, so it can be tried without installing it.
     */
    fun setSearchPath(directory: String?) {
        effectsLib?.tonewire_clap_set_search_path(directory ?: "")
    }

    /** Slow (it opens every plugin bundle): call it off the UI thread. */
    fun scan(): List<ClapPluginInfo> {
        val lib = effectsLib ?: return emptyList()
        val scan = lib.tonewire_clap_scan_create() ?: return emptyList()
        try {
            return (0 until lib.tonewire_clap_scan_count(scan)).mapNotNull { i ->
                val id = lib.tonewire_clap_scan_id(scan, i) ?: return@mapNotNull null
                ClapPluginInfo(
                    id = id,
                    name = lib.tonewire_clap_scan_name(scan, i) ?: id,
                    vendor = lib.tonewire_clap_scan_vendor(scan, i) ?: "",
                    isInstrument = lib.tonewire_clap_scan_is_instrument(scan, i) != 0,
                )
            }
        } finally {
            lib.tonewire_clap_scan_destroy(scan)
        }
    }
}

private val effectsLib: TonewireEffectsLib? by lazy {
    val file = NativeBundle.engineLibrary() ?: return@lazy null
    try {
        Native.load(file.absolutePath, TonewireEffectsLib::class.java)
    } catch (e: UnsatisfiedLinkError) {
        println("[tonewire] effects failed to load: ${e.message}")
        null
    }
}

/** JNA mirror of the parts of `tonewire_effects.h` and `tonewire_clap.h` used here. */
@Suppress("FunctionName")
internal interface TonewireEffectsLib : Library {
    fun tonewire_effect_create(type: Int, sampleRate: Double): Pointer?
    fun tonewire_effect_process(effect: Pointer, left: FloatArray, right: FloatArray, frames: Int)
    fun tonewire_effect_set_param(effect: Pointer, index: Int, value: Float)
    fun tonewire_effect_reset(effect: Pointer)
    fun tonewire_effect_destroy(effect: Pointer)

    fun tonewire_clap_set_search_path(path: String)
    fun tonewire_clap_scan_create(): Pointer?
    fun tonewire_clap_scan_count(scan: Pointer): Int
    fun tonewire_clap_scan_id(scan: Pointer, index: Int): String?
    fun tonewire_clap_scan_name(scan: Pointer, index: Int): String?
    fun tonewire_clap_scan_vendor(scan: Pointer, index: Int): String?
    fun tonewire_clap_scan_is_instrument(scan: Pointer, index: Int): Int
    fun tonewire_clap_scan_destroy(scan: Pointer)
}
