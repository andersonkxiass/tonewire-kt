// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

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
    OVERDRIVE(4, 3),
    /** A clean jazz amp and its cabinet, for a neck pickup: see [JazzAmpParam]. */
    JAZZ_AMP(5, 3);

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

/** A CLAP plugin found on this machine. [id] is what [LiveStream.setPedalPlugin] takes. */
data class ClapPluginInfo(val id: String, val name: String, val vendor: String, val isInstrument: Boolean)

object JazzAmpParam {
    /** 0 dark (1.8 kHz) .. 1 open (6 kHz); 0.48 is about 3.2 kHz, the default. */
    const val TONE = 0
    /** 0 .. 1, 0 to +6 dB at 180 Hz; 0.5 by default. */
    const val BODY = 1
    /** 0 none .. 0.5 a small cabinet (default) .. 1 a live room. */
    const val ROOM = 2
}
