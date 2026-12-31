// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import java.io.File
import kotlin.io.path.createTempDirectory
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/**
 * The built-in pedals, run offline through the same C the live chain runs, and the CLAP
 * scan against the fixture plugin. No device is opened.
 */
class EffectsTest {

    private val rate = 48000.0

    private fun available(): Boolean {
        if (!OfflineEffect.isAvailable) println("[skip] no audio engine library for this platform")
        return OfflineEffect.isAvailable
    }

    private fun sine(freq: Double, amplitude: Float, frames: Int = rate.toInt()) =
        FloatArray(frames) { (amplitude * sin(2 * PI * freq * it / rate)).toFloat() }

    private fun rms(x: FloatArray, from: Int = 0, to: Int = x.size): Double =
        sqrt((from until to).sumOf { x[it].toDouble() * x[it] } / (to - from))

    /** Amplitude of [freq] in [x] over [from] until the end, by a single DFT bin. */
    private fun magnitude(x: FloatArray, freq: Double, from: Int): Double {
        var re = 0.0
        var im = 0.0
        for (i in from until x.size) {
            re += x[i] * cos(2 * PI * freq * i / rate)
            im += x[i] * sin(2 * PI * freq * i / rate)
        }
        return 2 * sqrt(re * re + im * im) / (x.size - from)
    }

    /** Runs in blocks, as the audio thread would. */
    private fun OfflineEffect.run(left: FloatArray, right: FloatArray = left.copyOf(), block: Int = 128) {
        var i = 0
        while (i < left.size) {
            val n = minOf(block, left.size - i)
            val l = left.copyOfRange(i, i + n)
            val r = right.copyOfRange(i, i + n)
            process(l, r)
            l.copyInto(left, i)
            r.copyInto(right, i)
            i += n
        }
    }

    @Test
    fun gateLetsANoteThroughAndSilencesTheHissAfterIt() {
        if (!available()) return
        val random = Random(1)
        val frames = rate.toInt()
        val noteEnd = frames / 4
        val signal = FloatArray(frames) { i ->
            val note = if (i < noteEnd) 0.3f * sin(2 * PI * 220 * i / rate).toFloat() else 0f
            note + 0.0003f * (random.nextFloat() * 2 - 1) // hiss at about -75 dBFS
        }
        val hissIn = rms(signal, frames * 3 / 4)
        OfflineEffect.create(BuiltInEffect.GATE, rate).use { gate ->
            gate.setParam(GateParam.THRESHOLD_DB, -50f)
            gate.run(signal)
        }
        assertEquals(0.212, rms(signal, 2000, noteEnd), 0.01, "the note passes untouched")
        assertTrue(rms(signal, frames * 3 / 4) < hissIn / 100, "the hiss after it is gated by more than 40 dB")
    }

    @Test
    fun theJazzAmpKeepsTheBodyAndRollsOffTheTop() {
        if (!available()) return
        fun through(freq: Double, tone: Float): Double {
            val x = sine(freq, 0.05f) // quiet: below the compressor, so only the filters speak
            OfflineEffect.create(BuiltInEffect.JAZZ_AMP, rate).use { amp ->
                amp.setParam(JazzAmpParam.TONE, tone)
                amp.setParam(JazzAmpParam.ROOM, 0f)
                amp.reset()
                amp.run(x)
            }
            val from = x.size / 2
            return magnitude(x, freq, from) / magnitude(sine(freq, 0.05f), freq, from)
        }
        val body = through(180.0, 0.48f)
        val top = through(6000.0, 0.48f)
        println("[amp] gain at 180 Hz $body, at 6 kHz $top")
        // Both carry the amp's makeup gain, so the shape is read as top against body.
        assertTrue(body > 1.3, "the body is lifted (was $body)")
        assertTrue(top < body / 4, "the top sits more than 12 dB under the body (was ${top / body})")
        assertTrue(through(6000.0, 1f) > top * 2, "the tone knob opens it up")
    }

    @Test
    fun driveAddsHarmonicsThatGrowWithGain() {
        if (!available()) return
        fun thirdHarmonicRatio(gain: Float): Double {
            val x = sine(220.0, 0.1f)
            OfflineEffect.create(BuiltInEffect.OVERDRIVE, rate).use { drive ->
                drive.setParam(DriveParam.GAIN, gain)
                drive.setParam(DriveParam.TONE, 1f)
                drive.reset()
                drive.run(x)
            }
            val from = x.size / 2
            return magnitude(x, 660.0, from) / magnitude(x, 220.0, from)
        }
        val low = thirdHarmonicRatio(0f)
        val high = thirdHarmonicRatio(1f)
        println("[drive] 3rd harmonic / fundamental: gain 0 $low, gain 1 $high")
        assertTrue(high > 0.1, "full gain clips hard")
        assertTrue(high > low * 3, "more gain, more distortion")
    }

    @Test
    fun driveKeepsAliasingWellBelowTheNote() {
        if (!available()) return
        // A high note driven hard: its 7th harmonic (49 kHz) would fold to 1 kHz without
        // oversampling, a pitch that has nothing to do with the note.
        val x = sine(7000.0, 0.3f)
        OfflineEffect.create(BuiltInEffect.OVERDRIVE, rate).use { drive ->
            drive.setParam(DriveParam.GAIN, 1f)
            drive.setParam(DriveParam.TONE, 1f)
            drive.reset()
            drive.run(x)
        }
        val from = x.size / 2
        val fundamental = magnitude(x, 7000.0, from)
        val alias = magnitude(x, 1000.0, from)
        assertTrue(alias < fundamental / 20, "alias at 1 kHz is more than 26 dB down (was ${alias / fundamental})")
    }

    @Test
    fun driveOutputStaysFiniteAndBounded() {
        if (!available()) return
        val x = FloatArray(rate.toInt()) { if (it % 2000 < 1000) 1f else -1f } // full-scale square
        OfflineEffect.create(BuiltInEffect.OVERDRIVE, rate).use { drive ->
            drive.setParam(DriveParam.GAIN, 1f)
            drive.setParam(DriveParam.LEVEL, 1f)
            drive.run(x)
        }
        assertTrue(x.all { it.isFinite() && abs(it) < 4f })
    }

    /**
     * A bundle whose executable is not named after it - "Renamed Gain.clap" holding
     * Contents/MacOS/TonewireTestGain, as its Info.plist says. Common in real plugins
     * ("My Plugin.clap" with "MyPlugin" inside); the host must go by the Info.plist.
     */
    @Test
    fun scanFindsABundleWhoseExecutableHasAnotherName() {
        if (!available()) return
        val dir = createTempDirectory("clap-renamed").toFile()
        try {
            File("native/testdata/TonewireTestGain.clap").copyRecursively(File(dir, "Renamed Gain.clap"))
            ClapPlugins.setSearchPath(dir.absolutePath)
            val found = ClapPlugins.scan()
            assertTrue(found.any { it.id == "io.github.andersonkxiass.tonewire.test.gain" }, "found: $found")
        } finally {
            ClapPlugins.setSearchPath(null)
            dir.deleteRecursively()
        }
    }

    @Test
    fun scanFindsTheFixturePlugin() {
        if (!available()) return
        ClapPlugins.setSearchPath(File("native/testdata").absolutePath)
        try {
            val found = ClapPlugins.scan()
            assertTrue(found.any { it.id == "io.github.andersonkxiass.tonewire.test.gain" }, "found: $found")
        } finally {
            ClapPlugins.setSearchPath(null)
        }
    }

    @Test
    fun theGuitarPedalsAreThere() {
        val rate = 48_000.0
        // A pluck: a hard click, then a ringing 196 Hz tone.
        val n = 9600
        fun pluck() = FloatArray(n) { i -> (if (i < 48) 0.9f else 0f) + 0.2f * kotlin.math.sin(2 * Math.PI * 196 * i / rate).toFloat() * kotlin.math.exp(-i / 6000.0).toFloat() }
        // The compressor, fast, takes the click down against the tone.
        val l = pluck(); val r = pluck()
        OfflineEffect.create(BuiltInEffect.COMPRESSOR, rate).use { c ->
            c.setParam(CompressorParam.RATIO, 1f); c.setParam(CompressorParam.SOFTEN, 0.8f)
            c.process(l, r)
        }
        val before = pluck()
        // (By its energy: with no look-ahead the first few samples always pass.)
        fun click(x: FloatArray) = x.drop(if (x === before) 0 else 72).take(48).sumOf { (it * it).toDouble() }
        fun ring(x: FloatArray) = x.drop(2400).take(2400).sumOf { (it * it).toDouble() }
        assertTrue(click(l) / ring(l) < 0.6 * click(before) / ring(before), "the click is not tamed: ${click(l) / ring(l)} vs ${click(before) / ring(before)}")
        // The EQ's bass shelf lifts 100 Hz, its high cut drops 5 kHz.
        fun tone(hz: Double) = FloatArray(n) { i -> 0.1f * kotlin.math.sin(2 * Math.PI * hz * i / rate).toFloat() }
        fun level(hz: Double): Double {
            val a = tone(hz); val b = tone(hz)
            OfflineEffect.create(BuiltInEffect.EQ, rate).use { e ->
                e.setParam(EqParam.BASS_DB, 9f); e.setParam(EqParam.CUT_HZ, 1500f); e.process(a, b)
            }
            return a.drop(4800).maxOf { kotlin.math.abs(it) }.toDouble() / 0.1
        }
        assertTrue(level(80.0) > 2.0, "bass ${level(80.0)}")
        assertTrue(level(5000.0) < 0.15, "top ${level(5000.0)}")
        // The chorus moves the sound without losing it.
        val cl = tone(440.0); val cr = tone(440.0)
        OfflineEffect.create(BuiltInEffect.CHORUS, rate).use { it.process(cl, cr) }
        assertTrue(cl.drop(4800).maxOf { kotlin.math.abs(it) } in 0.05f..0.12f)
        assertTrue(cl.indices.drop(4800).any { kotlin.math.abs(cl[it] - cr[it]) > 0.005f }, "no stereo movement")
    }
}
