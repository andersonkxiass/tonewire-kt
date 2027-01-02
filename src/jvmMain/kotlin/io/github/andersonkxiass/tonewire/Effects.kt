// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer

/** See the common declaration for what each call does. */
actual class OfflineEffect private constructor(private val lib: TonewireEffectsLib, private var handle: Pointer?) : AutoCloseable {

    actual val latencyFrames: Int = handle?.let { lib.tonewire_effect_latency(it) } ?: 0

    actual fun setParam(index: Int, value: Float) {
        handle?.let { lib.tonewire_effect_set_param(it, index, value) }
    }

    actual fun process(left: FloatArray, right: FloatArray) {
        require(left.size == right.size) { "left and right differ in length" }
        process(left, right, left.size)
    }

    actual fun process(left: FloatArray, right: FloatArray, frames: Int) {
        require(frames in 0..minOf(left.size, right.size)) { "frames $frames exceeds the buffers" }
        val h = handle ?: return
        if (frames > 0) lib.tonewire_effect_process(h, left, right, frames)
    }

    actual fun reset() {
        handle?.let { lib.tonewire_effect_reset(it) }
    }

    actual override fun close() {
        val h = handle ?: return
        handle = null
        lib.tonewire_effect_destroy(h)
    }

    actual companion object {
        /** False where the engine library is not built (anything but macOS today). */
        actual val isAvailable: Boolean get() = effectsLib != null

        actual fun create(effect: BuiltInEffect, sampleRate: Double): OfflineEffect {
            val lib = effectsLib ?: throw IllegalStateException("tonewire engine library is not available")
            val handle = lib.tonewire_effect_create(effect.code, sampleRate)
                ?: throw IllegalArgumentException("could not create $effect at $sampleRate Hz")
            return OfflineEffect(lib, handle)
        }

        actual fun create(chain: EffectChain, sampleRate: Double): OfflineEffect {
            val lib = effectsLib ?: throw IllegalStateException("tonewire engine library is not available")
            val types = chain.types
            val settings = chain.settings
            val handle = lib.tonewire_chain_create(
                types,
                types.size,
                IntArray(settings.size) { settings[it].first },
                FloatArray(settings.size) { settings[it].second },
                settings.size,
                sampleRate,
            ) ?: throw IllegalArgumentException("could not create the chain at $sampleRate Hz")
            return OfflineEffect(lib, handle)
        }
    }
}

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
    fun tonewire_effect_latency(effect: Pointer): Int
    fun tonewire_effect_destroy(effect: Pointer)

    fun tonewire_chain_create(
        types: IntArray,
        count: Int,
        paramIndices: IntArray,
        paramValues: FloatArray,
        paramCount: Int,
        sampleRate: Double,
    ): Pointer?

    fun tonewire_clap_set_search_path(path: String)
    fun tonewire_clap_scan_create(): Pointer?
    fun tonewire_clap_scan_count(scan: Pointer): Int
    fun tonewire_clap_scan_id(scan: Pointer, index: Int): String?
    fun tonewire_clap_scan_name(scan: Pointer, index: Int): String?
    fun tonewire_clap_scan_vendor(scan: Pointer, index: Int): String?
    fun tonewire_clap_scan_is_instrument(scan: Pointer, index: Int): Int
    fun tonewire_clap_scan_destroy(scan: Pointer)
}
