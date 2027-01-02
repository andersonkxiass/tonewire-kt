// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.runner.RunWith
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.sin
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertTrue

/**
 * Effects over buffers on a phone, through JNI. What each effect does to a sound is tested
 * on the desktop, from the same C; here it is that the binding reaches it intact.
 */
@RunWith(AndroidJUnit4::class)
class AndroidOfflineEffectTest {

    private val rate = 48_000.0
    private fun sine(amplitude: Float, frames: Int) =
        FloatArray(frames) { (amplitude * sin(2 * PI * 220 * it / rate)).toFloat() }

    private val chain = EffectChain(
        EffectStep(BuiltInEffect.EQ, mapOf(EqParam.LOW_CUT_HZ to 90f)),
        EffectStep(BuiltInEffect.COMPRESSOR),
        EffectStep(BuiltInEffect.DE_ESSER),
        EffectStep(BuiltInEffect.REVERB, mapOf(ReverbParam.MIX to 0.2f)),
        EffectStep(BuiltInEffect.LIMITER, mapOf(LimiterParam.GAIN_DB to 18f, LimiterParam.CEILING_DB to -6f)),
    )

    @Test
    fun everyBuiltInEffectRuns() {
        assertTrue(OfflineEffect.isAvailable, "libtonewire.so did not load")
        for (effect in BuiltInEffect.entries) {
            OfflineEffect.create(effect, rate).use { fx ->
                val l = sine(0.3f, 5000)
                val r = l.copyOf()
                fx.process(l, r)
                assertTrue(l.all { it.isFinite() } && l.any { abs(it) > 0.01f }, "$effect")
            }
        }
    }

    @Test
    fun oneLongBufferIsTheSameAsManyShortOnes() {
        val whole = sine(0.3f, 100_000)
        val wholeRight = whole.copyOf()
        OfflineEffect.create(chain, rate).use { it.process(whole, wholeRight) }

        val pieces = sine(0.3f, 100_000)
        OfflineEffect.create(chain, rate).use { fx ->
            for (i in pieces.indices step 333) {
                val l = pieces.copyOfRange(i, minOf(i + 333, pieces.size))
                fx.process(l, l.copyOf())
                l.copyInto(pieces, i)
            }
        }
        assertContentEquals(whole, pieces)
        val peak = whole.maxOf { abs(it) }
        assertTrue(peak in 0.45f..0.502f, "the limiter's settings did not arrive (peak $peak)")
    }

    @Test
    fun settingsLatencyAndLimitsCarryAcross() {
        OfflineEffect.create(chain, rate).use { fx ->
            assertEquals(72, fx.latencyFrames)
            fx.setParam(EffectChain.MIX, 0f)
            fx.reset()
            val x = sine(0.3f, 4_000)
            val l = x.copyOf()
            fx.process(l, x.copyOf())
            assertContentEquals(x.copyOf(4_000 - 72), l.copyOfRange(72, 4_000))

            val partial = sine(0.3f, 2_000)
            fx.process(partial, partial.copyOf(), 1_500)
            assertContentEquals(sine(0.3f, 2_000).copyOfRange(1_500, 2_000), partial.copyOfRange(1_500, 2_000))
            assertFailsWith<IllegalArgumentException> { fx.process(partial, partial, 2_001) }
        }
        assertFailsWith<IllegalArgumentException> { OfflineEffect.create(chain, 0.0) }
    }

    @Test
    fun aClosedEffectIsInert() {
        val fx = OfflineEffect.create(chain, rate)
        fx.close()
        fx.close()
        fx.setParam(EffectChain.MIX, 0f)
        fx.reset()
        val l = sine(0.3f, 100)
        fx.process(l, l.copyOf())
        assertContentEquals(sine(0.3f, 100), l)
    }
}
