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
    JAZZ_AMP(5, 3),
    /** Dynamics: rounds a pick's attack off, evens a line out. See [CompressorParam]. */
    COMPRESSOR(6, 6),
    /** Frequencies: bass and treble shelves, a sweepable mid, a high and a low cut. See [EqParam]. */
    EQ(7, 7),
    /** Modulation: a swept short delay mixed back in. See [ChorusParam]. */
    CHORUS(8, 3),
    /** Sibilance: turns the top down only while it stands out of the rest. See [DeEsserParam]. */
    DE_ESSER(9, 3),
    /** Stereo width, which it can also make out of a mono signal. See [WidthParam]. */
    WIDTH(10, 2),
    /** A peak limiter, for the end of a chain. See [LimiterParam]. */
    LIMITER(11, 3);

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

object CompressorParam {
    /** -60 .. 0 dBFS. */
    const val THRESHOLD_DB = 0
    /** 1 .. 20. */
    const val RATIO = 1
    /** 0.1 .. 100 ms; under 2 ms it takes the pick's click off. */
    const val ATTACK_MS = 2
    /** 10 .. 1000 ms. */
    const val RELEASE_MS = 3
    /** 0 .. 24 dB. */
    const val MAKEUP_DB = 4
    /** 0 .. 1: how far each note's onset is taken down - a fingertip's attack, not a pick's. */
    const val SOFTEN = 5
}

object EqParam {
    /** -15 .. 15 dB, a shelf under 150 Hz. */
    const val BASS_DB = 0
    /** -15 .. 15 dB, a bell at [MID_HZ]. */
    const val MID_DB = 1
    /** 150 .. 6000 Hz. */
    const val MID_HZ = 2
    /** -15 .. 15 dB, a shelf over [TREBLE_HZ]. */
    const val TREBLE_DB = 3
    /** 500 .. 20000 Hz, a high cut. */
    const val CUT_HZ = 4
    /** 20 .. 1000 Hz, a low cut; under 20 it is off, the default. */
    const val LOW_CUT_HZ = 5
    /** 1000 .. 16000 Hz, where the treble shelf sits; 3000 by default. */
    const val TREBLE_HZ = 6
}

object ChorusParam {
    /** 0.05 .. 5 Hz. */
    const val RATE_HZ = 0
    /** 0 .. 10 ms. */
    const val DEPTH_MS = 1
    /** 0 dry .. 1 even. */
    const val MIX = 2
}

object DeEsserParam {
    /** 2000 .. 12000 Hz, where the sibilance starts; 5000 by default. */
    const val FREQ_HZ = 0
    /**
     * -40 .. 0 dB, -12 by default: how loud the top may be, relative to the whole signal,
     * before it is turned down. Relative, so a quiet take and a loud one are treated alike.
     */
    const val THRESHOLD_DB = 1
    /** 0 .. 24 dB, the most it is turned down; 8 by default. */
    const val RANGE_DB = 2
}

object WidthParam {
    /** 0 mono .. 1 as it came (default) .. 2 wide. Does nothing to a mono signal. */
    const val WIDTH = 0
    /** 0 (default) .. 1: sides made from the middle, which cancel when summed to mono. */
    const val SPREAD = 1
}

object LimiterParam {
    /** -24 .. 24 dB into the limiter; 0 by default. */
    const val GAIN_DB = 0
    /** -24 .. 0 dBFS: what no sample passes; -1 by default. */
    const val CEILING_DB = 1
    /** 10 .. 1000 ms; 100 by default. */
    const val RELEASE_MS = 2
}
