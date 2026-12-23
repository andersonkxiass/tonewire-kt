// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.pow
import kotlin.math.sin
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/**
 * The Neural Amp Modeler code compiled into the engine, run offline on the fixtures from
 * NeuralAmpModelerCore's own examples (native/testdata/nam). No audio device involved.
 */
class NamModelTest {

    private val dir = File("native/testdata/nam")
    private val tiny = File(dir, "wavenet.nam")
    private val standard = File(dir, "wavenet_a1_standard.nam")

    private fun available(): Boolean {
        if (!LiveAudio.isAvailable) println("[skip] no audio engine library for this platform")
        return LiveAudio.isAvailable
    }

    private fun sine(hz: Double, frames: Int, rate: Double = 48000.0, amplitude: Double = 0.3) =
        FloatArray(frames) { (amplitude * sin(2 * PI * hz * it / rate)).toFloat() }

    @Test
    fun readsWhatTheFileSaysAboutItself() {
        if (!available()) return
        NamModel.load(tiny, 48000.0).use { m ->
            assertEquals(48000.0, m.expectedRate)
            assertTrue(m.rateMatches)
            assertFalse(m.isImpulseResponse)
            // The file says loudness -20.02 dB; NAM normalizes to -18: about +2 dB.
            val expected = 10.0.pow((-18.0 + 20.020729064941406) / 20.0).toFloat()
            assertTrue(abs(m.normalizingGain - expected) < 1e-4f, "normalizing gain ${m.normalizingGain}")
        }
    }

    @Test
    fun aModelAtTheWrongRateSaysSo() {
        if (!available()) return
        NamModel.load(tiny, 44100.0).use { assertFalse(it.rateMatches) }
    }

    @Test
    fun turnsAStringIntoSomethingElseAndAlwaysTheSameThing() {
        if (!available()) return
        val input = sine(110.0, 9600)
        val first = input.copyOf().also { b -> NamModel.load(standard).use { it.process(b) } }
        val second = input.copyOf().also { b -> NamModel.load(standard).use { it.process(b) } }

        assertTrue(first.all { it.isFinite() })
        assertTrue(first.any { abs(it) > 1e-4f }, "the model went silent")
        assertTrue(first.indices.any { abs(first[it] - input[it]) > 1e-3f }, "the model did nothing")
        assertContentEquals(first, second, "same model, same input, different output")
    }

    @Test
    fun blockSizeDoesNotChangeTheSound() {
        if (!available()) return
        val input = sine(196.0, 4800)
        val whole = input.copyOf().also { b -> NamModel.load(standard).use { it.process(b) } }
        val chunked = input.copyOf()
        NamModel.load(standard).use { m ->
            var at = 0
            while (at < chunked.size) {
                val n = minOf(128, chunked.size - at)
                val block = chunked.copyOfRange(at, at + n)
                m.process(block)
                block.copyInto(chunked, at)
                at += n
            }
        }
        for (i in whole.indices) assertTrue(abs(whole[i] - chunked[i]) < 1e-5f, "differs at $i: ${whole[i]} vs ${chunked[i]}")
    }

    @Test
    fun aWavIsAnImpulseResponseThatReproducesItself() {
        if (!available()) return
        val ir = floatArrayOf(0.5f, 0.25f, -0.125f)
        val wav = File.createTempFile("cab", ".wav").apply { deleteOnExit(); writeBytes(floatWav(ir, 48000)) }
        NamModel.load(wav, 48000.0).use { m ->
            assertTrue(m.isImpulseResponse)
            assertTrue(m.rateMatches, "impulse responses adapt to the stream's rate")
            val impulse = FloatArray(16).also { it[0] = 1f }
            m.process(impulse)
            for (i in ir.indices) assertTrue(abs(impulse[i] - ir[i]) < 1e-5f, "tap $i: ${impulse[i]} vs ${ir[i]}")
            assertTrue(impulse.drop(ir.size).all { abs(it) < 1e-6f })
        }
    }

    @Test
    fun refusesAFileThatIsNotAModelWithAReason() {
        if (!available()) return
        val junk = File.createTempFile("junk", ".nam").apply { deleteOnExit(); writeText("{\"not\": \"a model\"}") }
        val error = assertFailsWith<ModelLoadException> { NamModel.load(junk) }
        assertTrue(!error.message.isNullOrBlank())
        println("[refused] ${error.message}")
    }

    /**
     * What a standard-size capture costs on this machine, as a share of real time, at the
     * 128-frame blocks the live app asks for. Must be well under 1 to play live.
     */
    @Test
    fun aStandardModelRunsFasterThanRealTime() {
        if (!available()) return
        val rate = 48000.0
        val seconds = 10
        val block = FloatArray(128)
        val input = sine(110.0, (rate * seconds).toInt())
        NamModel.load(standard, rate, 128).use { m ->
            repeat(200) { m.process(block) } // warm caches and the JIT around the call
            val start = System.nanoTime()
            var at = 0
            while (at + block.size <= input.size) {
                input.copyInto(block, 0, at, at + block.size)
                m.process(block)
                at += block.size
            }
            val spent = (System.nanoTime() - start) / 1e9
            val share = spent / seconds
            println("[bench] ${standard.name}: ${"%.3f".format(spent)} s for $seconds s of audio = ${"%.1f".format(share * 100)}% of one core")
            assertTrue(share < 0.8, "too slow to play live: ${share * 100}% of real time")
        }
    }

    /** A minimal IEEE-float mono WAV. */
    private fun floatWav(samples: FloatArray, rate: Int): ByteArray {
        val data = samples.size * 4
        return ByteBuffer.allocate(44 + data).order(ByteOrder.LITTLE_ENDIAN).apply {
            put("RIFF".toByteArray()); putInt(36 + data); put("WAVE".toByteArray())
            put("fmt ".toByteArray()); putInt(16); putShort(3); putShort(1); putInt(rate); putInt(rate * 4); putShort(4); putShort(32)
            put("data".toByteArray()); putInt(data)
            samples.forEach { putFloat(it) }
        }.array()
    }
}
