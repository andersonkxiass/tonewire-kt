// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer
import java.io.File
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.log10
import kotlin.math.pow
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * The effects a voice wants (low cut, de-esser, width, limiter) and the chain that runs
 * several as one, all offline through the C the engine runs.
 */
class EffectChainTest {

    private val rate = 48000.0
    private val second = 48000

    private fun available(): Boolean {
        if (!OfflineEffect.isAvailable) println("[skip] no audio engine library for this platform")
        return OfflineEffect.isAvailable
    }

    private fun sine(freq: Double, amplitude: Float, frames: Int = second) =
        FloatArray(frames) { (amplitude * sin(2 * PI * freq * it / rate)).toFloat() }

    private fun noise(amplitude: Float, frames: Int = second, seed: Int = 1): FloatArray {
        val random = Random(seed)
        return FloatArray(frames) { amplitude * (random.nextFloat() * 2 - 1) }
    }

    private operator fun FloatArray.plus(other: FloatArray) = FloatArray(size) { this[it] + other[it] }

    private fun db(ratio: Double) = 20 * log10(ratio)

    /** Amplitude of [freq] over the second half of [x], by a single DFT bin. */
    private fun magnitude(x: FloatArray, freq: Double): Double {
        val from = x.size / 2
        var re = 0.0
        var im = 0.0
        for (i in from until x.size) {
            re += x[i] * cos(2 * PI * freq * i / rate)
            im += x[i] * sin(2 * PI * freq * i / rate)
        }
        return 2 * sqrt(re * re + im * im) / (x.size - from)
    }

    /** Runs a copy of the input through, in blocks of [block], and returns both sides. */
    private fun OfflineEffect.through(
        left: FloatArray,
        right: FloatArray = left,
        block: Int = 128,
    ): Pair<FloatArray, FloatArray> {
        val outL = left.copyOf()
        val outR = right.copyOf()
        for (i in left.indices step block) {
            val end = minOf(i + block, left.size)
            val l = outL.copyOfRange(i, end)
            val r = outR.copyOfRange(i, end)
            process(l, r)
            l.copyInto(outL, i)
            r.copyInto(outR, i)
        }
        return outL to outR
    }

    private fun run(effect: BuiltInEffect, x: FloatArray, vararg params: Pair<Int, Float>) =
        OfflineEffect.create(effect, rate).use { fx ->
            params.forEach { (i, v) -> fx.setParam(i, v) }
            fx.reset()
            fx.through(x)
        }

    // ---- the effects -----------------------------------------------------------------

    @Test
    fun theLowCutTakesTheRumbleAndLeavesTheVoice() {
        if (!available()) return
        fun gain(hz: Double) =
            db(magnitude(run(BuiltInEffect.EQ, sine(hz, 0.1f), EqParam.LOW_CUT_HZ to 100f).first, hz) / 0.1)
        assertTrue(gain(30.0) < -18, "30 Hz at ${gain(30.0)} dB")
        assertEquals(-3.0, gain(100.0), 0.3)
        assertEquals(0.0, gain(1000.0), 0.2)
    }

    @Test
    fun theEqIsFlatUntilAskedAndItsTrebleShelfMoves() {
        if (!available()) return
        fun gain(hz: Double, vararg p: Pair<Int, Float>) =
            db(magnitude(run(BuiltInEffect.EQ, sine(hz, 0.1f), *p).first, hz) / 0.1)
        assertEquals(0.0, gain(40.0), 0.1, "the low cut is off by default")
        val air = arrayOf(EqParam.TREBLE_DB to 6f, EqParam.TREBLE_HZ to 10000f)
        assertTrue(gain(4000.0, *air) < 1.0, "4 kHz at ${gain(4000.0, *air)} dB")
        assertEquals(3.0, gain(10000.0, *air), 0.6)
        assertTrue(gain(4000.0, EqParam.TREBLE_DB to 6f) > 3.5, "the shelf starts at 3 kHz by default")
    }

    @Test
    fun theDeEsserTurnsDownAnEssAndNotAVowelWhateverTheLevel() {
        if (!available()) return
        for (level in listOf(1f, 0.05f)) {
            // An "s": the top is most of the sound.
            val ess = sine(8000.0, 0.3f * level) + sine(300.0, 0.03f * level)
            val essOut = run(BuiltInEffect.DE_ESSER, ess).first
            val cut = db(magnitude(essOut, 8000.0) / (0.3 * level))
            assertTrue(cut in -8.1..-5.0, "level $level: the ess went down by $cut dB")
            assertEquals(0.0, db(magnitude(essOut, 300.0) / (0.03 * level)), 0.3, "what is under it stays")

            // A vowel with the ordinary amount of top: passes through untouched, to the bit.
            val vowel = sine(300.0, 0.3f * level) + sine(8000.0, 0.01f * level)
            val vowelOut = run(BuiltInEffect.DE_ESSER, vowel).first
            val settled = second / 4
            assertContentEquals(
                vowel.copyOfRange(settled, second),
                vowelOut.copyOfRange(settled, second),
                "level $level: the vowel was changed",
            )
        }
    }

    @Test
    fun widthMakesSidesThatCancelInMono() {
        if (!available()) return
        val voice = noise(0.3f)
        val (l, r) = run(BuiltInEffect.WIDTH, voice, WidthParam.SPREAD to 1f)
        assertTrue(l.indices.maxOf { abs(l[it] - r[it]) } > 0.1f, "no stereo came out of the mono voice")
        assertTrue(l.indices.all { abs(0.5f * (l[it] + r[it]) - voice[it]) < 1e-6f }, "mono does not get the voice back")
    }

    @Test
    fun widthZeroIsMonoAndOneLeavesItAlone() {
        if (!available()) return
        val left = noise(0.3f, seed = 1)
        val right = noise(0.3f, seed = 2)
        OfflineEffect.create(BuiltInEffect.WIDTH, rate).use { fx ->
            val (l, r) = fx.through(left, right)
            assertTrue(l.indices.all { abs(l[it] - left[it]) < 1e-6f && abs(r[it] - right[it]) < 1e-6f })
            fx.setParam(WidthParam.WIDTH, 0f)
            fx.reset()
            val (ml, mr) = fx.through(left, right)
            assertContentEquals(ml, mr)
        }
    }

    @Test
    fun theLimiterHoldsItsCeiling() {
        if (!available()) return
        val out = run(
            BuiltInEffect.LIMITER, noise(0.9f),
            LimiterParam.GAIN_DB to 12f, LimiterParam.CEILING_DB to -3f,
        ).first
        val ceiling = 10.0.pow(-3 / 20.0)
        val peak = out.maxOf { abs(it) }.toDouble()
        assertTrue(peak <= ceiling + 1e-5 && peak > ceiling * 0.99, "peak $peak against $ceiling")
        // Under the ceiling it does nothing at all.
        val quiet = noise(0.1f)
        assertContentEquals(quiet, run(BuiltInEffect.LIMITER, quiet).first)
    }

    @Test
    fun theNewEffectsStayFiniteAtTheirExtremesAndAtEveryRate() {
        if (!available()) return
        val x = FloatArray(8000) { if (it % 200 < 100) 1f else -1f }
        for (effect in listOf(BuiltInEffect.EQ, BuiltInEffect.DE_ESSER, BuiltInEffect.WIDTH, BuiltInEffect.LIMITER)) {
            for (at in listOf(8000.0, 44100.0, 192000.0)) for (value in listOf(-1e6f, 1e6f)) {
                OfflineEffect.create(effect, at).use { fx ->
                    repeat(effect.paramCount) { fx.setParam(it, value) }
                    val out = fx.through(x).first
                    assertTrue(out.all { it.isFinite() && abs(it) < 100f }, "$effect at $at Hz, all at $value")
                }
            }
        }
    }

    // ---- the chain -------------------------------------------------------------------

    /** A chain with everything in it a voice would go through. */
    private val voiceChain = EffectChain(
        EffectStep(BuiltInEffect.GATE, mapOf(GateParam.THRESHOLD_DB to -50f)),
        EffectStep(BuiltInEffect.EQ, mapOf(EqParam.LOW_CUT_HZ to 90f, EqParam.TREBLE_DB to 4f)),
        EffectStep(BuiltInEffect.COMPRESSOR, mapOf(CompressorParam.THRESHOLD_DB to -24f, CompressorParam.MAKEUP_DB to 6f)),
        EffectStep(BuiltInEffect.DE_ESSER),
        EffectStep(BuiltInEffect.WIDTH, mapOf(WidthParam.SPREAD to 0.4f)),
        EffectStep(BuiltInEffect.DELAY, mapOf(DelayParam.MIX to 0.1f)),
        EffectStep(BuiltInEffect.REVERB, mapOf(ReverbParam.MIX to 0.15f)),
        EffectStep(BuiltInEffect.LIMITER),
    )

    @Test
    fun aChainIsItsEffectsInOrder() {
        if (!available()) return
        val x = noise(0.4f)
        var byHand = x to x
        voiceChain.steps.forEach { step ->
            OfflineEffect.create(step.effect, rate).use { fx ->
                step.params.forEach { (i, v) -> fx.setParam(i, v) }
                fx.reset()
                byHand = fx.through(byHand.first, byHand.second)
            }
        }
        val (l, r) = OfflineEffect.create(voiceChain, rate).use { it.through(x) }
        assertContentEquals(byHand.first, l)
        assertContentEquals(byHand.second, r)
    }

    @Test
    fun theBlockSizeDoesNotChangeTheSound() {
        if (!available()) return
        val x = noise(0.4f)
        val reference = OfflineEffect.create(voiceChain, rate).use { it.through(x, block = 128) }
        for (block in listOf(1, 97, 256, 1000, second)) {
            val out = OfflineEffect.create(voiceChain, rate).use { it.through(x, block = block) }
            assertContentEquals(reference.first, out.first, "left, in blocks of $block")
            assertContentEquals(reference.second, out.second, "right, in blocks of $block")
        }
    }

    @Test
    fun theDrySignalLinesUpWithALookAhead() {
        if (!available()) return
        val x = noise(0.4f)
        val compressor = EffectStep(BuiltInEffect.COMPRESSOR)
        // A ratio of 1 compresses nothing: only the look-ahead's delay is left, and a half
        // and half mix must be that same signal, not a comb of two.
        val idle = EffectStep(BuiltInEffect.COMPRESSOR, mapOf(CompressorParam.RATIO to 1f))
        for (chain in listOf(
            EffectChain(listOf(compressor, compressor), mix = 0f),
            EffectChain(listOf(idle, idle), mix = 0.5f),
            EffectChain(compressor.copy(bypassed = true), idle),
        )) {
            OfflineEffect.create(chain, rate).use { fx ->
                assertEquals(144, fx.latencyFrames, "two look-aheads of 1.5 ms")
                val out = fx.through(x).first
                val off = (fx.latencyFrames until x.size).maxOf { abs(out[it] - x[it - fx.latencyFrames]) }
                assertTrue(off < 1e-6f, "off by $off in $chain")
            }
        }
        OfflineEffect.create(BuiltInEffect.EQ, rate).use { assertEquals(0, it.latencyFrames) }
    }

    @Test
    fun turningAStepOffAndOnDoesNotClick() {
        if (!available()) return
        val x = sine(100.0, 0.25f)
        val chain = EffectChain(EffectStep(BuiltInEffect.LIMITER, mapOf(LimiterParam.GAIN_DB to 6f)))
        OfflineEffect.create(chain, rate).use { fx ->
            val out = FloatArray(x.size)
            for (i in x.indices step 480) {
                if (i == 14400) fx.setParam(EffectChain.bypass(0), 1f)
                if (i == 28800) fx.setParam(EffectChain.bypass(0), 0f)
                val l = x.copyOfRange(i, i + 480)
                fx.process(l, l.copyOf())
                l.copyInto(out, i)
            }
            assertEquals(0.5f, out.copyOfRange(9600, 14400).max(), 0.01f, "heard")
            assertEquals(0.25f, out.copyOfRange(19200, 28800).max(), 0.01f, "bypassed")
            assertEquals(0.5f, out.copyOfRange(38400, 48000).max(), 0.01f, "heard again")
            // The steepest the louder sine gets is 0.0065 a sample; a switch would jump far more.
            val jump = (1 until out.size).maxOf { abs(out[it] - out[it - 1]) }
            assertTrue(jump < 0.01f, "a jump of $jump")
        }
    }

    @Test
    fun aStepsParameterReachesThatStepOnly() {
        if (!available()) return
        val eq = EffectStep(BuiltInEffect.EQ)
        OfflineEffect.create(EffectChain(eq, eq), rate).use { fx ->
            fx.setParam(EffectChain.param(1, EqParam.BASS_DB), 12f)
            fx.reset()
            assertEquals(12.0, db(magnitude(fx.through(sine(40.0, 0.1f)).first, 40.0) / 0.1), 0.5)
            // Out of range: ignored, not a crash.
            fx.setParam(EffectChain.param(15, 0), 1f)
            fx.setParam(-1, 1f)
            fx.setParam(200, 1f)
        }
    }

    @Test
    fun aChainRefusesWhatItCannotHold() {
        val eq = EffectStep(BuiltInEffect.EQ)
        assertFailsWith<IllegalArgumentException> { EffectChain() }
        assertFailsWith<IllegalArgumentException> { EffectChain(List(17) { eq }) }
        assertFailsWith<IllegalArgumentException> { EffectChain(EffectStep(BuiltInEffect.EQ, mapOf(7 to 0f))) }
        assertFailsWith<IllegalArgumentException> { EffectChain.param(16, 0) }
        assertFailsWith<IllegalArgumentException> { EffectChain.param(0, 255) }
    }

    // ---- heard and exported ------------------------------------------------------------

    interface TestSynthLib : Library {
        fun test_synth_create(): Pointer?
        fun test_synth_destroy(synth: Pointer)
    }

    /** The point of a chain: in the engine and offline it is one sound. */
    @Test
    fun anInsertedChainSoundsAsItIsExported() {
        if (!available()) return
        val file = File("native/testdata/libtonewire_test_synth.dylib").absoluteFile
        val synthLib = Native.load(file.path, TestSynthLib::class.java)
        val synth = assertNotNull(synthLib.test_synth_create())
        val ratio = EffectChain.param(2, CompressorParam.RATIO)
        try {
            fun render(chain: EffectChain?): FloatArray =
                PlaybackEngine.create(
                    FluidSynthRef(Pointer.nativeValue(synth), file.path),
                    channels = 1, sampleRate = rate, blockCapacity = 512,
                ).use { engine ->
                    if (chain != null) {
                        assertTrue(engine.setInsert(0, 0, chain))
                        assertTrue(engine.setInsertParam(0, 0, ratio, 8f))
                    }
                    engine.schedule(
                        longArrayOf(100, 5000, 6000, 9000),
                        intArrayOf(
                            MidiEvent.noteOn(0, 60, 127), MidiEvent.noteOff(0, 60),
                            MidiEvent.noteOn(0, 60, 40), MidiEvent.noteOff(0, 60),
                        ),
                    )
                    engine.OfflineRender(512).use { r ->
                        FloatArray(512 * 40).also { out ->
                            repeat(40) { r.render(512); r.masterLeft(512).copyInto(out, it * 512) }
                        }
                    }
                }
            val dry = render(null)
            val heard = render(voiceChain)
            val exported = OfflineEffect.create(voiceChain, rate).use { fx ->
                fx.setParam(ratio, 8f)
                fx.through(dry, block = 300).first
            }
            assertTrue(heard.any { abs(it) > 0.1f }, "nothing sounded")
            assertContentEquals(exported, heard)
        } finally {
            synthLib.test_synth_destroy(synth)
        }
    }
}
