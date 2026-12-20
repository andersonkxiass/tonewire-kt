// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer
import com.sun.jna.ptr.DoubleByReference
import com.sun.jna.ptr.IntByReference
import java.io.File

/**
 * An instrument plugged into an audio interface, heard live: the Kotlin face of
 * `native/tonewire_live.c`.
 *
 * Only control crosses into the JVM - listing devices, opening, setting a gain, reading
 * a meter, draining the tuner tap - all at UI rates. The sound itself goes from the
 * input to the output inside CoreAudio's callback and never touches a JVM thread, which
 * is the only way to keep a garbage-collection pause from being heard.
 */
object LiveAudio {

    /** False where the engine library is not built (anything but macOS today). */
    val isAvailable: Boolean get() = lib != null

    /** Every device the system knows, inputs and outputs alike, in the system's order. */
    fun devices(): List<AudioDevice> {
        val lib = lib ?: return emptyList()
        val count = lib.tonewire_live_list_devices(null, 0)
        if (count <= 0) return emptyList()
        val ids = IntArray(count)
        val listed = lib.tonewire_live_list_devices(ids, count).coerceAtMost(count)

        val name = ByteArray(NAME_CAPACITY)
        val inputs = IntByReference()
        val outputs = IntByReference()
        val rate = DoubleByReference()
        val transport = IntByReference()
        val flags = IntByReference()
        return (0 until listed).mapNotNull { i ->
            val id = ids[i]
            if (lib.tonewire_live_device_info(id, name, name.size, inputs, outputs, rate, transport, flags) != 0) {
                return@mapNotNull null
            }
            AudioDevice(
                id = id,
                name = Native.toString(name, "UTF-8"),
                inputChannels = inputs.value,
                outputChannels = outputs.value,
                sampleRate = rate.value,
                transport = Transport.of(transport.value),
                isDefaultInput = flags.value and FLAG_DEFAULT_INPUT != 0,
                isDefaultOutput = flags.value and FLAG_DEFAULT_OUTPUT != 0,
            )
        }
    }

    /**
     * A number that changes whenever a device is plugged in or out, or a system default
     * changes. Poll it and re-read [devices] when it moves.
     */
    fun devicesGeneration(): Int = lib?.tonewire_live_devices_generation() ?: 0

    fun micPermission(): MicPermission =
        MicPermission.entries.getOrElse(lib?.tonewire_live_mic_permission() ?: 3) { MicPermission.GRANTED }

    /** Shows the system prompt if it has never been shown. Asynchronous: poll [micPermission]. */
    fun requestMicPermission() {
        lib?.tonewire_live_request_mic_permission()
    }

    /**
     * Opens [input]'s channel [inputChannel] (0-based) and plays it out of [output].
     *
     * [bufferFrames] is asked of the devices (0 leaves them alone); smaller is less
     * latency and more risk of clicks. [sampleRate] likewise (0 keeps the input's).
     * The stream starts with monitoring off: see [LiveStream.monitor].
     *
     * @throws LiveAudioException when CoreAudio refuses, with the step that failed.
     */
    fun open(
        input: AudioDevice,
        inputChannel: Int,
        output: AudioDevice,
        bufferFrames: Int = 128,
        sampleRate: Double = 0.0,
    ): LiveStream {
        val lib = lib ?: throw LiveAudioException(LiveAudioException.Stage.UNAVAILABLE, 0)
        val stage = IntByReference()
        val status = IntByReference()
        val handle = lib.tonewire_live_open(input.id, inputChannel, output.id, bufferFrames, sampleRate, stage, status)
            ?: throw LiveAudioException(LiveAudioException.Stage.of(stage.value), status.value)
        return LiveStream(lib, handle, input, output)
    }

    private const val NAME_CAPACITY = 256
    private const val FLAG_DEFAULT_INPUT = 1
    private const val FLAG_DEFAULT_OUTPUT = 2

    private val lib: TonewireLiveLib? by lazy {
        val file = NativeBundle.engineLibrary() ?: return@lazy null
        try {
            Native.load(file.absolutePath, TonewireLiveLib::class.java)
        } catch (e: UnsatisfiedLinkError) {
            println("[LiveAudio] native library failed to load: ${e.message}")
            null
        }
    }
}

data class AudioDevice(
    /** CoreAudio's id. Stable while the device stays plugged in, not across reconnects. */
    val id: Int,
    val name: String,
    val inputChannels: Int,
    val outputChannels: Int,
    val sampleRate: Double,
    val transport: Transport,
    val isDefaultInput: Boolean,
    val isDefaultOutput: Boolean,
) {
    val hasInput: Boolean get() = inputChannels > 0
    val hasOutput: Boolean get() = outputChannels > 0
}

/** How a device is attached - what tells an audio interface from the Mac's own microphone. */
enum class Transport(private val code: String?) {
    BUILT_IN("bltn"),
    USB("usb "),
    THUNDERBOLT("thun"),
    FIREWIRE("1394"),
    PCI("pci "),
    BLUETOOTH("blue"),
    BLUETOOTH_LE("blea"),
    AIRPLAY("airp"),
    HDMI("hdmi"),
    DISPLAY_PORT("dprt"),
    AVB("eavb"),
    AGGREGATE("grup"),
    VIRTUAL("virt"),
    CONTINUITY("ccwd"),
    UNKNOWN(null);

    /** Wireless links add tens of milliseconds and cannot be fixed by a buffer size. */
    val isWireless: Boolean get() = this == BLUETOOTH || this == BLUETOOTH_LE || this == AIRPLAY

    companion object {
        fun of(fourCC: Int): Transport {
            val text = String(
                charArrayOf(
                    (fourCC ushr 24 and 0xFF).toChar(),
                    (fourCC ushr 16 and 0xFF).toChar(),
                    (fourCC ushr 8 and 0xFF).toChar(),
                    (fourCC and 0xFF).toChar(),
                )
            )
            return entries.firstOrNull { it.code == text } ?: UNKNOWN
        }
    }
}

/** The effect chain's slots, in the order the guitar goes through them. Matches the C enum. */
enum class ChainSlot { AMP, CAB }

data class SlotInfo(
    /** What the model was trained at; null when the file does not say. */
    val expectedRate: Double?,
    /** False when the stream runs at another rate and the model cannot adapt: it will sound off. */
    val rateMatches: Boolean,
    val isImpulseResponse: Boolean,
)

class ModelLoadException(message: String) : Exception(message)

/** AVAuthorizationStatus, in its own order. */
enum class MicPermission { NOT_ASKED, RESTRICTED, DENIED, GRANTED }

class LiveAudioException(val stage: Stage, val status: Int) :
    Exception("live audio failed at ${stage.name.lowercase()} (OSStatus $status)") {

    enum class Stage {
        UNAVAILABLE, COMPONENT, ENABLE_IO, DEVICE, FORMAT, CALLBACK, INIT, START, ALLOC, CHANNEL;

        companion object {
            /** The native codes, which start at COMPONENT = 1. */
            fun of(code: Int): Stage = entries.getOrElse(code) { DEVICE }
        }
    }
}

/** What the meters show, read since the last read. */
data class LiveMeters(
    /** Peak share of the block time the effect chain used: near 1 means dropouts. */
    val dspLoad: Float,
    /** Peak of the raw input, before gain - this is what says the interface is clipping. */
    val inputPeak: Float,
    val outputPeak: Float,
    /** Blocks that touched full scale since the stream opened. */
    val clips: Int,
    /** Blocks that could not be filled: clicks the player heard. */
    val xruns: Int,
    /** Deepest gain reduction of the output limiter since the last read, in dB; 0 when idle. */
    val limitingDb: Float = 0f,
)

/**
 * One open connection from an input channel to an output. Every method is safe from any
 * thread; after [close] they do nothing.
 */
class LiveStream internal constructor(
    private val lib: TonewireLiveLib,
    private var handle: Pointer?,
    val input: AudioDevice,
    val output: AudioDevice,
) : AutoCloseable {

    /** The rate both sides run at, as the input device reports it after opening. */
    val sampleRate: Double = lib.tonewire_live_sample_rate(handle!!)

    /** The buffer the input device actually took, which may differ from what was asked. */
    val bufferFrames: Int = lib.tonewire_live_buffer_frames(handle!!)

    /** True when input and output are on two different devices, joined by a ring. */
    val isBridged: Boolean get() = input.id != output.id

    /** Linear gain on the input; 1 is unity. */
    var inputGain: Float = 1f
        set(value) {
            field = value
            withHandle { lib.tonewire_live_set_input_gain(it, value) }
        }

    var outputGain: Float = 1f
        set(value) {
            field = value
            withHandle { lib.tonewire_live_set_output_gain(it, value) }
        }

    /** Whether the input is heard at all. Starts off: a built-in mic beside built-in speakers howls. */
    var monitor: Boolean = false
        set(value) {
            field = value
            withHandle { lib.tonewire_live_set_monitor(it, if (value) 1 else 0) }
        }

    /**
     * Takes the selected channel and the next as a stereo pair - a modeler's processed
     * output, often its USB 1/2 - instead of one channel played on both sides.
     */
    fun setInputStereo(stereo: Boolean) {
        withHandle { lib.tonewire_live_set_input_stereo(it, if (stereo) 1 else 0) }
    }

    /**
     * True when the input and output are two devices joined into one private aggregate
     * device: one clock, no ring, about two buffers less latency than the fallback.
     */
    val usesAggregate: Boolean
        @Synchronized get() = handle?.let { lib.tonewire_live_uses_aggregate(it) != 0 } ?: false

    fun setInputChannel(channel: Int) {
        withHandle { lib.tonewire_live_set_input_channel(it, channel) }
    }

    fun readMeters(): LiveMeters = synchronized(this) {
        val h = handle ?: return LiveMeters(0f, 0f, 0f, 0, 0)
        LiveMeters(
            dspLoad = lib.tonewire_live_dsp_load(h),
            inputPeak = lib.tonewire_live_input_peak(h),
            outputPeak = lib.tonewire_live_output_peak(h),
            clips = lib.tonewire_live_clips(h),
            xruns = lib.tonewire_live_xruns(h),
            limitingDb = lib.tonewire_live_limiting_db(h),
        )
    }

    /**
     * Loads [file] into [slot] - a `.nam` capture for the amp, a `.wav` impulse response
     * (or a `.nam`) for the cabinet - or empties the slot when [file] is null. Slow: it
     * parses and prewarms the model on the calling thread while the old one keeps playing,
     * then swaps instantly. Call it off the UI thread.
     *
     * @throws ModelLoadException with NAM's own explanation when the file is refused.
     */
    fun loadSlot(slot: ChainSlot, file: File?): SlotInfo? = synchronized(this) {
        val h = handle ?: return null
        val error = ByteArray(512)
        if (lib.tonewire_live_set_slot(h, slot.ordinal, file?.absolutePath, error, error.size) != 0) {
            throw ModelLoadException(Native.toString(error, "UTF-8").ifBlank { "could not load ${file?.name}" })
        }
        slotInfo(slot)
    }

    fun setSlotBypass(slot: ChainSlot, bypass: Boolean) =
        withHandle { lib.tonewire_live_set_slot_bypass(it, slot.ordinal, if (bypass) 1 else 0) }

    /** What is loaded in [slot], or null when it is empty. */
    fun slotInfo(slot: ChainSlot): SlotInfo? = synchronized(this) {
        val h = handle ?: return null
        val rate = DoubleByReference()
        val rateOk = IntByReference()
        val ir = IntByReference()
        if (lib.tonewire_live_slot_info(h, slot.ordinal, rate, rateOk, ir) == 0) return null
        SlotInfo(expectedRate = rate.value.takeIf { it > 0 }, rateMatches = rateOk.value != 0, isImpulseResponse = ir.value != 0)
    }

    /**
     * Puts [effect] in [pedal] (0 until [PEDALS]) at [position], or empties it when null.
     * [params] holds values by parameter index (see [GateParam], [DriveParam], ...) and is
     * applied before the pedal is heard.
     */
    fun setPedal(pedal: Int, effect: BuiltInEffect?, position: PedalPosition, params: FloatArray = FloatArray(0)) {
        withHandle {
            if (lib.tonewire_live_set_pedal(it, pedal, effect?.code ?: 0, position.ordinal, params, params.size) != 0) {
                throw PedalLoadException("could not put $effect in pedal $pedal")
            }
        }
    }

    /**
     * Puts the CLAP plugin [pluginId] (see [ClapPlugins.scan]) in [pedal], or empties it
     * when null, and returns its parameters. The plugin runs in this process. Slow (it
     * loads and activates the plugin): call it off the UI thread.
     *
     * @throws PedalLoadException when the plugin cannot be found or started.
     */
    fun setPedalPlugin(pedal: Int, pluginId: String?, position: PedalPosition): List<PluginParam> = synchronized(this) {
        val h = handle ?: return emptyList()
        val error = ByteArray(512)
        if (lib.tonewire_live_set_pedal_plugin(h, pedal, pluginId, position.ordinal, error, error.size) != 0) {
            throw PedalLoadException(Native.toString(error, "UTF-8").ifBlank { "could not load $pluginId" })
        }
        pluginParams(pedal)
    }

    /** A CLAP pedal's parameters; empty for a built-in one. */
    fun pluginParams(pedal: Int): List<PluginParam> = synchronized(this) {
        val h = handle ?: return emptyList()
        val id = IntByReference()
        val name = ByteArray(256)
        val min = DoubleByReference()
        val max = DoubleByReference()
        val default = DoubleByReference()
        (0 until lib.tonewire_live_pedal_param_count(h, pedal)).mapNotNull { i ->
            if (lib.tonewire_live_pedal_param_info(h, pedal, i, id, name, min, max, default) != 0) return@mapNotNull null
            PluginParam(id.value, Native.toString(name, "UTF-8"), min.value, max.value, default.value)
        }
    }

    /**
     * Sets parameter [param] of the effect in [pedal]: an index for a built-in effect, a
     * [PluginParam.id] for a plugin. Reaches the audio thread at its next block.
     */
    fun setPedalParam(pedal: Int, param: Int, value: Float) =
        withHandle { lib.tonewire_live_set_pedal_param(it, pedal, param, value) }

    fun setPedalBypass(pedal: Int, bypass: Boolean) =
        withHandle { lib.tonewire_live_set_pedal_bypass(it, pedal, if (bypass) 1 else 0) }

    /** The effect code in [pedal] ([BuiltInEffect.code], or [CLAP_EFFECT_CODE]); 0 when empty. */
    fun pedalType(pedal: Int): Int = synchronized(this) { handle?.let { lib.tonewire_live_pedal_type(it, pedal) } ?: 0 }

    /** Guitar-in to ear, from what the devices say about themselves. */
    fun latencyMillis(): Double = synchronized(this) { handle?.let { lib.tonewire_live_latency_ms(it) } ?: 0.0 }

    /** False once either device has been unplugged; the stream should then be closed. */
    fun isAlive(): Boolean = synchronized(this) { handle?.let { lib.tonewire_live_is_alive(it) != 0 } ?: false }

    /** Raw input samples since the last call, mono, into [into]. Returns how many. */
    fun readTap(into: FloatArray): Int = synchronized(this) {
        handle?.let { lib.tonewire_live_read_tap(it, into, into.size) } ?: 0
    }

    @Synchronized
    override fun close() {
        val h = handle ?: return
        handle = null
        lib.tonewire_live_close(h)
    }

    private inline fun withHandle(block: (Pointer) -> Unit) {
        synchronized(this) { handle?.let(block) }
    }

    companion object {
        /** How many pedals the live chain holds. Matches TONEWIRE_LIVE_PEDALS. */
        const val PEDALS = 8
    }
}

/** JNA mirror of `tonewire_live.h`. Names and order must match the C. */
@Suppress("FunctionName")
internal interface TonewireLiveLib : Library {
    fun tonewire_live_list_devices(ids: IntArray?, capacity: Int): Int
    fun tonewire_live_device_info(
        id: Int, name: ByteArray, nameCapacity: Int,
        inputChannels: IntByReference, outputChannels: IntByReference,
        sampleRate: DoubleByReference, transport: IntByReference, flags: IntByReference,
    ): Int
    fun tonewire_live_devices_generation(): Int
    fun tonewire_live_mic_permission(): Int
    fun tonewire_live_request_mic_permission()

    fun tonewire_live_open(
        inputDevice: Int, inputChannel: Int, outputDevice: Int,
        bufferFrames: Int, sampleRate: Double, stage: IntByReference, status: IntByReference,
    ): Pointer?
    fun tonewire_live_close(live: Pointer)
    fun tonewire_live_set_input_gain(live: Pointer, linear: Float)
    fun tonewire_live_set_output_gain(live: Pointer, linear: Float)
    fun tonewire_live_set_monitor(live: Pointer, on: Int)
    fun tonewire_live_set_input_channel(live: Pointer, channel: Int)
    fun tonewire_live_set_input_stereo(live: Pointer, stereo: Int)
    fun tonewire_live_uses_aggregate(live: Pointer): Int
    fun tonewire_live_limiting_db(live: Pointer): Float
    fun tonewire_live_input_peak(live: Pointer): Float
    fun tonewire_live_output_peak(live: Pointer): Float
    fun tonewire_live_clips(live: Pointer): Int
    fun tonewire_live_xruns(live: Pointer): Int
    fun tonewire_live_sample_rate(live: Pointer): Double
    fun tonewire_live_buffer_frames(live: Pointer): Int
    fun tonewire_live_latency_ms(live: Pointer): Double
    fun tonewire_live_is_alive(live: Pointer): Int
    fun tonewire_live_read_tap(live: Pointer, dst: FloatArray, capacity: Int): Int
    fun tonewire_live_set_slot(live: Pointer, slot: Int, path: String?, error: ByteArray, capacity: Int): Int
    fun tonewire_live_set_slot_bypass(live: Pointer, slot: Int, bypass: Int)
    fun tonewire_live_slot_info(live: Pointer, slot: Int, expectedRate: DoubleByReference, rateOk: IntByReference, impulseResponse: IntByReference): Int
    fun tonewire_live_dsp_load(live: Pointer): Float
    fun tonewire_live_set_pedal(live: Pointer, pedal: Int, type: Int, position: Int, params: FloatArray, count: Int): Int
    fun tonewire_live_set_pedal_plugin(live: Pointer, pedal: Int, pluginId: String?, position: Int, error: ByteArray, capacity: Int): Int
    fun tonewire_live_set_pedal_param(live: Pointer, pedal: Int, param: Int, value: Float)
    fun tonewire_live_set_pedal_bypass(live: Pointer, pedal: Int, bypass: Int)
    fun tonewire_live_pedal_type(live: Pointer, pedal: Int): Int
    fun tonewire_live_pedal_param_count(live: Pointer, pedal: Int): Int
    fun tonewire_live_pedal_param_info(
        live: Pointer, pedal: Int, index: Int, id: IntByReference, name: ByteArray,
        min: DoubleByReference, max: DoubleByReference, default: DoubleByReference,
    ): Int
}
