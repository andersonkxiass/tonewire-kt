// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer
import java.io.File

/**
 * The parts of the plugin-hosting C API the tests drive directly: `tonewire_effects.h`,
 * `tonewire_clap.h`, `tonewire_vst3.h`, `tonewire_bridge.h` and the editor calls of
 * `tonewire_engine.h`. Test-only: the library's public API does not expose these.
 */
@Suppress("FunctionName")
internal interface NativeHostLib : Library {
    fun tonewire_effect_create(type: Int, sampleRate: Double): Pointer?
    fun tonewire_effect_process(effect: Pointer, left: FloatArray, right: FloatArray, frames: Int)
    fun tonewire_effect_output_pairs(effect: Pointer): Int
    fun tonewire_effect_set_param(effect: Pointer, index: Int, value: Float)
    fun tonewire_effect_destroy(effect: Pointer)

    fun tonewire_engine_editor_available(effect: Pointer): Int
    fun tonewire_engine_editor_open(effect: Pointer, title: String?): Int
    fun tonewire_engine_editor_close(effect: Pointer)

    fun tonewire_clap_set_search_path(path: String?)
    fun tonewire_clap_create(pluginId: String, sampleRate: Double, maxFrames: Int): Pointer?
    fun tonewire_clap_create_instrument(pluginId: String, sampleRate: Double, maxFrames: Int): Pointer?
    fun tonewire_clap_accepts_notes(effect: Pointer): Int
    fun tonewire_clap_note_on(effect: Pointer, channel: Int, key: Int, velocity: Int)
    fun tonewire_clap_note_off(effect: Pointer, channel: Int, key: Int)
    fun tonewire_clap_all_notes_off(effect: Pointer, channel: Int)
    fun tonewire_clap_pitch_bend(effect: Pointer, channel: Int, value: Int)
    fun tonewire_clap_param_count(effect: Pointer): Int
    fun tonewire_clap_param_info(
        effect: Pointer,
        index: Int,
        outId: com.sun.jna.ptr.IntByReference,
        name: ByteArray,
        outMin: com.sun.jna.ptr.DoubleByReference,
        outMax: com.sun.jna.ptr.DoubleByReference,
        outDefault: com.sun.jna.ptr.DoubleByReference,
    ): Int
    fun tonewire_clap_gui_available(effect: Pointer): Int
    fun tonewire_clap_gui_is_open(effect: Pointer): Int

    fun tonewire_vst3_set_search_path(path: String?)
    fun tonewire_vst3_scan_create(): Pointer?
    fun tonewire_vst3_scan_count(scan: Pointer): Int
    fun tonewire_vst3_scan_id(scan: Pointer, index: Int): String?
    fun tonewire_vst3_scan_name(scan: Pointer, index: Int): String?
    fun tonewire_vst3_scan_is_instrument(scan: Pointer, index: Int): Int
    fun tonewire_vst3_scan_destroy(scan: Pointer)
    fun tonewire_vst3_create(pluginId: String, asInstrument: Int, sampleRate: Double, maxFrames: Int): Pointer?
    fun tonewire_vst3_gui_is_open(effect: Pointer): Int

    fun tonewire_bridge_create(
        hostBinary: String,
        searchPath: String?,
        pluginId: String,
        asInstrument: Int,
        sampleRate: Double,
        maxFrames: Int,
    ): Pointer?
    fun tonewire_bridge_queue_midi(effect: Pointer, message: Int)
    fun tonewire_bridge_is_isolated(effect: Pointer): Int
    fun tonewire_bridge_is_alive(effect: Pointer): Int
    fun tonewire_bridge_late_blocks(effect: Pointer): Long
    fun tonewire_bridge_child_pid(effect: Pointer): Int
}

private val hostLib: NativeHostLib? by lazy {
    NativeBundle.engineLibrary()?.let { Native.load(it.absolutePath, NativeHostLib::class.java) }
}

/** The binding, or null (with a `[skip]` line) where no engine library is built. */
internal fun nativeHostLib(): NativeHostLib? {
    if (hostLib == null) println("[skip] no audio engine library for this platform")
    return hostLib
}

/** The folder holding the CLAP test fixture, or null (with a `[skip]` line) where it is not built. */
internal fun fixtureDir(): String? {
    val dir = File("native/testdata")
    if (!File(dir, "TonewireTestGain.clap").isDirectory) {
        println("[skip] CLAP test fixture not built")
        return null
    }
    return dir.absolutePath
}

/** Reports why a test is returning early, so a pass that checked nothing can be told apart. */
internal fun skip(reason: String) {
    println("[skip] $reason")
}
