// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Memory
import com.sun.jna.Native
import com.sun.jna.NativeLibrary
import com.sun.jna.Pointer

/**
 * The synth the engine plays through: a FluidSynth instance that the caller made, loaded
 * its SoundFonts into, and keeps alive for as long as the engine runs.
 *
 * The engine neither links nor ships FluidSynth. It takes the synth's [address] (for a
 * JNA `Pointer`, `Pointer.nativeValue(pointer)`) and looks up `fluid_synth_process`,
 * `_noteon`, `_noteoff`, `_cc`, `_pitch_bend` and `_all_notes_off` in [library]: a path,
 * or a name the system resolves. It must be the library the synth came from.
 *
 * Make the synth with `synth.audio-groups` and `synth.audio-channels` set to the engine's
 * channel count: each MIDI channel then renders to its own stereo pair, which is what
 * gives every channel a strip of its own. Program and bank changes are not events the
 * engine carries; make them on the synth directly.
 */
class FluidSynthRef(val address: Long, val library: String = "fluidsynth") {
    init {
        require(address != 0L) { "synth address is null" }
    }
}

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

/**
 * Score playback: an output device (miniaudio, which is CoreAudio on macOS) pulling the
 * caller's FluidSynth through a mixer. The Kotlin face of `native/tonewire_audio.c`.
 *
 * **Strips.** One per MIDI channel ([channels] of them), plus a pool that the extra output
 * buses of a multi-output instrument plugin are drawn from: [strips] counts both. Each
 * strip has gain, pan, mute, solo, a meter and [insertSlots] inserts that run pre-fader;
 * the master has inserts too, addressed as [MASTER]. FluidSynth's reverb and chorus are
 * global sends whose return lands on the master, not on a strip.
 *
 * **Time.** Events are queued at absolute sample positions on the clock [samplePosition]
 * reads, and applied on exactly that sample. Queue ahead of the clock: an event whose
 * moment has passed is played at once and counted in [lateEvents].
 *
 * **Threads.** The audio is rendered in C on the device's thread and never enters the JVM.
 * [schedule] and [clearScheduled] may be called from any thread. Chain changes (inserts,
 * instruments, parameters) should come from one control thread, and editors open on the
 * main thread. Chain changes reach the audio thread at the start of the next block, so a
 * plugin just placed is not reachable through [PluginSlot] until a block has rendered.
 *
 * Starts with the device stopped: call [start] to hear it, or render with [OfflineRender].
 */
class PlaybackEngine private constructor(
    private val lib: TonewirePlaybackLib,
    private var handle: Pointer?,
    /** Strips with a MIDI channel: what notes are addressed to and instruments sit on. */
    val channels: Int,
    val sampleRate: Double,
    /** The most frames one block can hold, whether from the device or [OfflineRender]. */
    val blockCapacity: Int,
) : AutoCloseable {

    private val engine: Pointer get() = handle ?: throw IllegalStateException("engine is closed")

    /** Every strip: the channels, then the pool that multi-output instruments draw on. */
    val strips: Int = lib.tonewire_engine_strip_count(engine)

    var isRunning: Boolean = false
        private set

    /** Opens the default output device and starts rendering. No-op if already running. */
    fun start() {
        if (isRunning) return
        if (lib.tonewire_engine_start(engine) != 0) throw PlaybackException("the output device would not open")
        isRunning = true
    }

    /** Closes the device. Queued events and the clock stay where they are. */
    fun stop() {
        lib.tonewire_engine_stop(engine)
        isRunning = false
    }

    // ---- mixer ----------------------------------------------------------------------

    /** Linear; 1 is unity. */
    fun setGain(strip: Int, value: Float) = lib.tonewire_engine_set_gain(engine, strip, value)

    /** -1 left .. 1 right. Unity at centre: panning attenuates the far side only. */
    fun setPan(strip: Int, value: Float) = lib.tonewire_engine_set_pan(engine, strip, value)
    fun setMuted(strip: Int, muted: Boolean) = lib.tonewire_engine_set_muted(engine, strip, if (muted) 1 else 0)

    /** While any strip is soloed, only soloed strips are heard. */
    fun setSoloed(strip: Int, soloed: Boolean) = lib.tonewire_engine_set_soloed(engine, strip, if (soloed) 1 else 0)

    var masterGain: Float
        get() = lib.tonewire_engine_get_master_gain(engine)
        set(value) = lib.tonewire_engine_set_master_gain(engine, value)

    /** The strip's peak over the last block, post-fader, linear. */
    fun peak(strip: Int): Float = lib.tonewire_engine_peak(engine, strip)
    val masterPeak: Float get() = lib.tonewire_engine_master_peak(engine)
    fun clearMeters() = lib.tonewire_engine_clear_meters(engine)

    /** Two blocks of the size the device is asking for; null until the first block has run. */
    val latencyMillis: Double? get() = lib.tonewire_engine_latency_ms(engine).takeIf { it > 0.0 }

    /** Blocks the engine could not fill. More than zero means the callback is failing. */
    val xruns: Int get() = lib.tonewire_engine_xruns(engine)

    // ---- events ---------------------------------------------------------------------

    /**
     * Queues [count] events: [messages] (see [MidiEvent]) at [times], absolute sample
     * positions in non-decreasing order. Returns how many were accepted: fewer than
     * [count] means the queue is full and the rest were dropped, so send the remainder later.
     */
    fun schedule(times: LongArray, messages: IntArray, count: Int = times.size): Int {
        require(count in 0..minOf(times.size, messages.size)) { "count $count exceeds the arrays" }
        if (count == 0) return 0
        return lib.tonewire_engine_schedule(engine, times, messages, count)
    }

    /** Drops every queued event. Notes already sounding keep sounding: send note-offs. */
    fun clearScheduled() = lib.tonewire_engine_clear_events(engine)

    /** Frames rendered since the engine was made: the clock events are queued against. */
    val samplePosition: Long get() = lib.tonewire_engine_sample_position(engine)

    /** Events applied after their sample because they were queued too late. */
    val lateEvents: Long get() = lib.tonewire_engine_late_events(engine)

    // ---- inserts and instruments ----------------------------------------------------

    /**
     * Puts a built-in effect in [slot] of [strip] ([MASTER] for the master), or clears the
     * slot with null. The effect starts with its own defaults; set them with [setInsertParam].
     */
    fun setInsert(strip: Int, slot: Int, effect: BuiltInEffect?): Boolean =
        lib.tonewire_engine_set_insert(engine, strip, slot, effect?.code ?: 0) == 0

    /**
     * Puts a CLAP or VST3 plugin in a slot, by the id [ClapPlugins] or [Vst3Plugins]
     * reported. False if it could not be loaded. Loading is slow and may block: not from
     * a UI thread that has to keep drawing.
     */
    fun setInsertPlugin(strip: Int, slot: Int, pluginId: String): Boolean =
        lib.tonewire_engine_set_insert_plugin(engine, strip, slot, pluginId) == 0

    /** A built-in effect's parameter index (see [ReverbParam] etc.) or a plugin's param id. */
    fun setInsertParam(strip: Int, slot: Int, param: Int, value: Float): Boolean =
        lib.tonewire_engine_set_insert_param(engine, strip, slot, param, value) == 0

    /**
     * Lets an instrument plugin play MIDI [channel] in place of the synth, or gives the
     * channel back to the synth with null. False if the plugin would not load or takes no
     * notes. Its extra output buses, if any, get strips of their own: see [instrumentBuses].
     */
    fun setInstrument(channel: Int, pluginId: String?): Boolean =
        lib.tonewire_engine_set_instrument(engine, channel, pluginId) == 0

    /**
     * Releases every note instrument plugins are holding, on [channel] or on all of them
     * (-1). The synth is not told: stop it with an [MidiEvent.allNotesOff] or on the synth.
     */
    fun allNotesOff(channel: Int = -1) {
        lib.tonewire_engine_all_notes_off(engine, channel)
    }

    /**
     * The strip each of [channel]'s instrument output buses renders to, bus 0 first (always
     * the channel itself). Empty when the channel has no instrument plugin.
     */
    fun instrumentBuses(channel: Int): List<Int> =
        (0 until lib.tonewire_engine_bus_count(engine, channel)).mapNotNull { bus ->
            lib.tonewire_engine_bus_strip(engine, channel, bus).takeIf { it >= 0 }
        }

    /** What [channel]'s instrument calls output bus [bus], where it says (CLAP only). */
    fun instrumentBusName(channel: Int, bus: Int): String? =
        effectAt(PluginSlot.Instrument(channel))?.let { lib.tonewire_clap_output_name(it, bus) }?.takeIf { it.isNotBlank() }

    // ---- the plugin in a slot ---------------------------------------------------------

    /** Whether something is in [slot]: a plugin or, for an insert, a built-in effect. */
    fun isOccupied(slot: PluginSlot): Boolean = effectAt(slot) != null

    fun hasEditor(slot: PluginSlot): Boolean = effectAt(slot)?.let { lib.tonewire_engine_editor_available(it) == 1 } ?: false

    /** Opens the plugin's own window. Main thread. */
    fun openEditor(slot: PluginSlot, title: String): Boolean =
        effectAt(slot)?.let { lib.tonewire_engine_editor_open(it, title) == 0 } ?: false

    fun closeEditor(slot: PluginSlot) {
        effectAt(slot)?.let(lib::tonewire_engine_editor_close)
    }

    /**
     * The plugin's state, opaque, for saving with a document. Null when there is none to
     * give: a built-in effect, a plugin without state, or one that is not a CLAP plugin
     * hosted in this process.
     */
    fun saveState(slot: PluginSlot): ByteArray? {
        val effect = effectAt(slot) ?: return null
        var buffer = ByteArray(STATE_INITIAL_BYTES)
        var written = lib.tonewire_clap_state_save(effect, buffer, buffer.size)
        if (written < 0) {
            // The plugin said how much room it needs.
            buffer = ByteArray(-written)
            written = lib.tonewire_clap_state_save(effect, buffer, buffer.size)
        }
        return if (written > 0) buffer.copyOf(written) else null
    }

    /** Restores what [saveState] gave. False if the plugin refused it. */
    fun loadState(slot: PluginSlot, state: ByteArray): Boolean {
        if (state.isEmpty()) return false
        val effect = effectAt(slot) ?: return false
        return lib.tonewire_clap_state_load(effect, state, state.size) == 0
    }

    /** Health of a plugin running in its own process; null for one hosted here. */
    fun health(slot: PluginSlot): PluginHealth? {
        val effect = effectAt(slot) ?: return null
        // Asked first and apart: is_alive answers 0 for an in-process effect too.
        if (lib.tonewire_bridge_is_isolated(effect) != 1) return null
        return PluginHealth(
            alive = lib.tonewire_bridge_is_alive(effect) == 1,
            lateBlocks = lib.tonewire_bridge_late_blocks(effect),
            pid = lib.tonewire_bridge_child_pid(effect),
        )
    }

    /** Looked up on every call: the audio thread swaps these, so a kept pointer would dangle. */
    private fun effectAt(slot: PluginSlot): Pointer? = when (slot) {
        is PluginSlot.Insert -> lib.tonewire_engine_insert_effect(engine, slot.strip, slot.slot)
        is PluginSlot.Instrument -> lib.tonewire_engine_instrument(engine, slot.channel)
    }

    // ---- offline ----------------------------------------------------------------------

    /**
     * Renders the engine with no device, as fast as the machine allows: for exporting a
     * mix and its stems. The device must be [stop]ped; [render] refuses while it runs.
     *
     * Buffers are native and reused for every block. Close it when done.
     */
    inner class OfflineRender(val maxFrames: Int = blockCapacity) : AutoCloseable {
        init {
            require(maxFrames in 1..blockCapacity) { "maxFrames must be 1..$blockCapacity" }
        }

        private val bytes = maxFrames * Float.SIZE_BYTES.toLong()
        private val stems = Array(strips * 2) { Memory(bytes) }
        private val stemTable = Memory(stems.size * Native.POINTER_SIZE.toLong()).also { table ->
            stems.forEachIndexed { i, buffer -> table.setPointer(i.toLong() * Native.POINTER_SIZE, buffer) }
        }
        private val masterL = Memory(bytes)
        private val masterR = Memory(bytes)
        private val fxL = Memory(bytes)
        private val fxR = Memory(bytes)

        /** Renders the next [frames] and advances the clock. Then read them with the getters. */
        fun render(frames: Int) {
            require(frames in 1..maxFrames) { "frames must be 1..$maxFrames" }
            if (isRunning) throw IllegalStateException("stop the device before rendering offline")
            val done = lib.tonewire_engine_render_offline(engine, frames, stemTable, masterL, masterR, fxL, fxR)
            if (done != frames) throw PlaybackException("the engine refused to render")
        }

        fun masterLeft(frames: Int): FloatArray = masterL.getFloatArray(0, frames)
        fun masterRight(frames: Int): FloatArray = masterR.getFloatArray(0, frames)

        /** A strip's own post-fader contribution: the stems sum to the master (before its inserts and gain). */
        fun stemLeft(strip: Int, frames: Int): FloatArray = stems[strip * 2].getFloatArray(0, frames)
        fun stemRight(strip: Int, frames: Int): FloatArray = stems[strip * 2 + 1].getFloatArray(0, frames)

        /** The synth's reverb and chorus return, which belongs to no strip. */
        fun fxLeft(frames: Int): FloatArray = fxL.getFloatArray(0, frames)
        fun fxRight(frames: Int): FloatArray = fxR.getFloatArray(0, frames)

        override fun close() {
            stems.forEach { it.close() }
            stemTable.close()
            masterL.close()
            masterR.close()
            fxL.close()
            fxR.close()
        }
    }

    /** Stops the device and frees the engine and every plugin in it. The synth is the caller's to free, after this. */
    override fun close() {
        val h = handle ?: return
        handle = null
        isRunning = false
        lib.tonewire_engine_destroy(h)
    }

    companion object {
        /** The master bus, where a strip index is asked for. */
        const val MASTER = -1

        /** The most channels an engine can have. */
        const val MAX_CHANNELS = 32

        private const val STATE_INITIAL_BYTES = 64 * 1024

        /** False where the engine library is not built (anything but macOS today). */
        val isAvailable: Boolean get() = playbackLib != null

        /** Insert slots on every strip and on the master. */
        val insertSlots: Int get() = playbackLib?.tonewire_engine_insert_slots() ?: 0

        /**
         * Makes an engine over [synth], with the device stopped.
         *
         * [channels] must match the synth's audio groups. [fxPairs] is how many of the
         * synth's effect returns to mix in (FluidSynth: 1 for reverb and chorus together,
         * 0 for none). [blockCapacity] caps the frames in one block.
         *
         * @throws PlaybackException where the engine is unavailable, the synth library
         *   cannot be resolved, or the engine refuses the arguments.
         */
        fun create(
            synth: FluidSynthRef,
            channels: Int = 16,
            fxPairs: Int = 1,
            sampleRate: Double = 44100.0,
            blockCapacity: Int = 4096,
        ): PlaybackEngine {
            require(channels in 1..MAX_CHANNELS) { "channels must be 1..$MAX_CHANNELS" }
            val lib = playbackLib ?: throw PlaybackException("tonewire engine library is not available on this platform")
            val fluid = try {
                NativeLibrary.getInstance(synth.library)
            } catch (e: UnsatisfiedLinkError) {
                throw PlaybackException("synth library ${synth.library} could not be loaded: ${e.message}")
            }
            fun function(name: String): Pointer = try {
                fluid.getFunction(name)
            } catch (e: UnsatisfiedLinkError) {
                throw PlaybackException("$name not found in ${synth.library}")
            }

            val handle = lib.tonewire_engine_create(
                Pointer(synth.address),
                function("fluid_synth_process"),
                function("fluid_synth_noteon"),
                function("fluid_synth_noteoff"),
                function("fluid_synth_cc"),
                function("fluid_synth_pitch_bend"),
                function("fluid_synth_all_notes_off"),
                channels,
                fxPairs,
                blockCapacity,
                sampleRate,
            ) ?: throw PlaybackException("the engine refused $channels channels, $fxPairs fx pairs, $blockCapacity frames")
            return PlaybackEngine(lib, handle, channels, sampleRate, blockCapacity)
        }

        /**
         * Runs plugins created from now on in a child process each, so one that crashes
         * silences its strip instead of taking the app down. Off by default: it costs a
         * process per plugin and a little latency. Plugins already loaded stay where they are.
         *
         * Returns false when asked to isolate and no plugin host ships for this platform.
         */
        fun isolatePlugins(isolate: Boolean): Boolean {
            val lib = playbackLib ?: return false
            if (!isolate) {
                lib.tonewire_engine_set_plugin_host("")
                return true
            }
            val host = NativeBundle.pluginHost() ?: return false
            lib.tonewire_engine_set_plugin_host(host.absolutePath)
            return true
        }
    }
}

/** A VST3 plugin found on this machine. [id] carries the `vst3:` prefix the engine expects. */
data class Vst3PluginInfo(val id: String, val name: String, val vendor: String, val isInstrument: Boolean)

/**
 * The VST3 plugins installed here: `~/Library/Audio/Plug-Ins/VST3`,
 * `/Library/Audio/Plug-Ins/VST3`, and one extra folder of your choice.
 */
object Vst3Plugins {

    /** Also look in [directory] (null clears it), for scanning and for loading. */
    fun setSearchPath(directory: String?) {
        playbackLib?.tonewire_vst3_set_search_path(directory ?: "")
    }

    /** Slow (it opens every plugin bundle): call it off the UI thread. */
    fun scan(): List<Vst3PluginInfo> {
        val lib = playbackLib ?: return emptyList()
        val scan = lib.tonewire_vst3_scan_create() ?: return emptyList()
        try {
            return (0 until lib.tonewire_vst3_scan_count(scan)).mapNotNull { i ->
                val id = lib.tonewire_vst3_scan_id(scan, i) ?: return@mapNotNull null
                Vst3PluginInfo(
                    id = PREFIX + id,
                    name = lib.tonewire_vst3_scan_name(scan, i) ?: id,
                    vendor = lib.tonewire_vst3_scan_vendor(scan, i) ?: "",
                    isInstrument = lib.tonewire_vst3_scan_is_instrument(scan, i) != 0,
                )
            }
        } finally {
            lib.tonewire_vst3_scan_destroy(scan)
        }
    }

    /** Matches TONEWIRE_VST3_PREFIX in tonewire_audio.c. */
    const val PREFIX = "vst3:"
}

private val playbackLib: TonewirePlaybackLib? by lazy {
    val file = NativeBundle.engineLibrary() ?: return@lazy null
    try {
        Native.load(file.absolutePath, TonewirePlaybackLib::class.java)
    } catch (e: UnsatisfiedLinkError) {
        println("[tonewire] playback failed to load: ${e.message}")
        null
    }
}

/** JNA mirror of `tonewire_engine.h`, and the plugin calls it needs from the other headers. */
@Suppress("FunctionName")
internal interface TonewirePlaybackLib : Library {
    fun tonewire_engine_create(
        synth: Pointer,
        processFn: Pointer,
        noteOnFn: Pointer,
        noteOffFn: Pointer,
        ccFn: Pointer,
        bendFn: Pointer,
        allNotesOffFn: Pointer,
        strips: Int,
        fxPairs: Int,
        capacity: Int,
        sampleRate: Double,
    ): Pointer?

    fun tonewire_engine_start(engine: Pointer): Int
    fun tonewire_engine_stop(engine: Pointer)
    fun tonewire_engine_destroy(engine: Pointer)

    fun tonewire_engine_set_gain(engine: Pointer, strip: Int, value: Float)
    fun tonewire_engine_set_pan(engine: Pointer, strip: Int, value: Float)
    fun tonewire_engine_set_muted(engine: Pointer, strip: Int, value: Int)
    fun tonewire_engine_set_soloed(engine: Pointer, strip: Int, value: Int)
    fun tonewire_engine_set_master_gain(engine: Pointer, value: Float)
    fun tonewire_engine_get_master_gain(engine: Pointer): Float
    fun tonewire_engine_peak(engine: Pointer, strip: Int): Float
    fun tonewire_engine_master_peak(engine: Pointer): Float
    fun tonewire_engine_clear_meters(engine: Pointer)
    fun tonewire_engine_latency_ms(engine: Pointer): Double
    fun tonewire_engine_xruns(engine: Pointer): Int

    fun tonewire_engine_schedule(engine: Pointer, times: LongArray, messages: IntArray, count: Int): Int
    fun tonewire_engine_clear_events(engine: Pointer)
    fun tonewire_engine_sample_position(engine: Pointer): Long
    fun tonewire_engine_late_events(engine: Pointer): Long

    fun tonewire_engine_insert_slots(): Int
    fun tonewire_engine_render_offline(
        engine: Pointer,
        frames: Int,
        stems: Pointer,
        masterL: Pointer,
        masterR: Pointer,
        fxL: Pointer,
        fxR: Pointer,
    ): Int
    fun tonewire_engine_strip_count(engine: Pointer): Int
    fun tonewire_engine_bus_count(engine: Pointer, channel: Int): Int
    fun tonewire_engine_bus_strip(engine: Pointer, channel: Int, bus: Int): Int
    fun tonewire_engine_set_plugin_host(path: String)
    fun tonewire_engine_set_insert(engine: Pointer, chain: Int, slot: Int, type: Int): Int
    fun tonewire_engine_set_insert_plugin(engine: Pointer, chain: Int, slot: Int, pluginId: String): Int
    fun tonewire_engine_set_insert_param(engine: Pointer, chain: Int, slot: Int, param: Int, value: Float): Int
    fun tonewire_engine_set_instrument(engine: Pointer, chain: Int, pluginId: String?): Int
    fun tonewire_engine_all_notes_off(engine: Pointer, chain: Int): Int
    fun tonewire_engine_instrument(engine: Pointer, chain: Int): Pointer?
    fun tonewire_engine_insert_effect(engine: Pointer, chain: Int, slot: Int): Pointer?
    fun tonewire_engine_editor_available(effect: Pointer): Int
    fun tonewire_engine_editor_open(effect: Pointer, title: String): Int
    fun tonewire_engine_editor_close(effect: Pointer)

    fun tonewire_clap_state_save(effect: Pointer, out: ByteArray, capacity: Int): Int
    fun tonewire_clap_state_load(effect: Pointer, data: ByteArray, size: Int): Int
    fun tonewire_clap_output_name(effect: Pointer, index: Int): String?

    fun tonewire_bridge_is_isolated(effect: Pointer): Int
    fun tonewire_bridge_is_alive(effect: Pointer): Int
    fun tonewire_bridge_late_blocks(effect: Pointer): Long
    fun tonewire_bridge_child_pid(effect: Pointer): Int

    fun tonewire_vst3_set_search_path(path: String)
    fun tonewire_vst3_scan_create(): Pointer?
    fun tonewire_vst3_scan_count(scan: Pointer): Int
    fun tonewire_vst3_scan_id(scan: Pointer, index: Int): String?
    fun tonewire_vst3_scan_name(scan: Pointer, index: Int): String?
    fun tonewire_vst3_scan_vendor(scan: Pointer, index: Int): String?
    fun tonewire_vst3_scan_is_instrument(scan: Pointer, index: Int): Int
    fun tonewire_vst3_scan_destroy(scan: Pointer)
}
