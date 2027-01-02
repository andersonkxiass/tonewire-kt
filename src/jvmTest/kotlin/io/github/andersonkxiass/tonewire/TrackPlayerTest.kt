// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.sin
import kotlin.random.Random
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** Recordings played by the engine, rendered offline so that every sample can be checked. */
class TrackPlayerTest {

    private val rate = 48000.0
    private val block = 512
    private val fade = 240 // 5 ms

    private val opened = mutableListOf<AutoCloseable>()

    @AfterTest
    fun tearDown() = opened.asReversed().forEach { it.close() }

    private fun <T : AutoCloseable> T.tracked(): T = also { opened += it }

    private fun available(): Boolean {
        if (!PlaybackEngine.isAvailable) println("[skip] no audio engine library for this platform")
        return PlaybackEngine.isAvailable
    }

    private fun noise(frames: Int, seed: Int = 1): FloatArray {
        val random = Random(seed)
        return FloatArray(frames) { 0.4f * (random.nextFloat() * 2 - 1) }
    }

    private fun clip(left: FloatArray, right: FloatArray? = null) =
        AudioClip(left.size.toLong(), if (right == null) 1 else 2).tracked().also { it.write(0, left, right) }

    private fun player(vararg clips: AudioClip) = TrackPlayer(rate, clips.size).tracked().also {
        clips.forEachIndexed { i, clip -> it.setTrack(i, clip) }
    }

    /** An engine with the device closed, and its output as it is rendered. */
    private inner class Rig(val player: TrackPlayer) {
        val engine = PlaybackEngine.create(player, block).tracked()
        private val offline = engine.OfflineRender(block).tracked()

        fun render(frames: Int): Pair<FloatArray, FloatArray> {
            val l = FloatArray(frames)
            val r = FloatArray(frames)
            var done = 0
            while (done < frames) {
                val n = minOf(block, frames - done)
                offline.render(n)
                offline.masterLeft(n).copyInto(l, done)
                offline.masterRight(n).copyInto(r, done)
                done += n
            }
            return l to r
        }

        fun left(frames: Int) = render(frames).first
    }

    private fun steepest(x: FloatArray) = (1 until x.size).maxOf { abs(x[it] - x[it - 1]) }

    @Test
    fun itPlaysExactlyWhatWasRecordedThenStops() {
        if (!available()) return
        val left = noise(2000, 1)
        val right = noise(2000, 2)
        val rig = Rig(player(clip(left, right)))
        assertEquals(2000L, rig.player.length)
        assertTrue(rig.left(600).all { it == 0f }, "it sounded before it was played")
        assertEquals(0L, rig.player.position)

        rig.player.play()
        assertTrue(rig.player.isPlaying)
        val (l, r) = rig.render(3000)
        assertContentEquals(left, l.copyOf(2000))
        assertContentEquals(right, r.copyOf(2000))
        assertTrue(l.drop(2000).all { it == 0f })
        assertFalse(rig.player.isPlaying)
        assertEquals(2000L, rig.player.position)

        rig.player.play() // at the end: from the top
        assertContentEquals(left, rig.left(2000))
    }

    @Test
    fun aMonoClipComesOutOnBothSides() {
        if (!available()) return
        val voice = noise(1000)
        val rig = Rig(player(clip(voice)))
        rig.player.play()
        val (l, r) = rig.render(1000)
        assertContentEquals(voice, l)
        assertContentEquals(voice, r)
    }

    @Test
    fun pausingHoldsThePlaceAndResumingGoesOnFromIt() {
        if (!available()) return
        val x = noise(20_000)
        val rig = Rig(player(clip(x)))
        rig.player.play()
        rig.render(5120)
        rig.player.pause()
        assertFalse(rig.player.isPlaying)
        val tail = rig.left(1024)
        assertTrue(tail.take(fade / 2).any { it != 0f }, "it was cut, not faded")
        assertTrue(tail.drop(fade).all { it == 0f }, "it goes on after the pause")
        assertEquals(5120L, rig.player.position)

        rig.player.play()
        val resumed = rig.left(2048)
        assertContentEquals(x.copyOfRange(5120 + fade, 5120 + 2048), resumed.copyOfRange(fade, 2048))
    }

    @Test
    fun seekingLandsOnTheFrame() {
        if (!available()) return
        val x = noise(20_000)
        val rig = Rig(player(clip(x)))
        rig.player.seek(7000)
        assertEquals(7000L, rig.player.position, "before the engine has even run")
        rig.player.play()
        assertContentEquals(x.copyOfRange(7000 + fade, 8000), rig.left(1000).copyOfRange(fade, 1000))
        assertEquals(8000L, rig.player.position)

        rig.player.seek(300)
        assertContentEquals(x.copyOfRange(300 + fade, 1300), rig.left(1000).copyOfRange(fade, 1000))
        rig.player.seek(-5)
        assertEquals(0L, rig.player.position)
        rig.player.seek(1_000_000)
        assertEquals(20_000L, rig.player.position)
    }

    @Test
    fun aLoopRepeatsUntilItIsCleared() {
        if (!available()) return
        val x = noise(10_000)
        val rig = Rig(player(clip(x)))
        rig.player.setLoop(2000, 5000)
        rig.player.play()
        val out = rig.left(11_000)
        assertContentEquals(x.copyOf(5000), out.copyOf(5000), "into the loop from before it")
        for (pass in 0..1) {
            val at = 5000 + pass * 3000
            assertContentEquals(
                x.copyOfRange(2000 + fade, 5000), out.copyOfRange(at + fade, at + 3000), "pass $pass",
            )
        }
        assertEquals(2000L, rig.player.position)
        rig.player.clearLoop()
        rig.render(8000)
        assertFalse(rig.player.isPlaying)
        assertEquals(10_000L, rig.player.position)
    }

    @Test
    fun loopingAWholeClipIsSeamless() {
        if (!available()) return
        val x = noise(1000)
        val rig = Rig(player(clip(x)))
        rig.player.setLoop(0, 1000)
        rig.player.play()
        val out = rig.left(3000)
        for (pass in 0..2) assertContentEquals(x, out.copyOfRange(pass * 1000, (pass + 1) * 1000))
    }

    @Test
    fun noneOfItClicks() {
        if (!available()) return
        // 100 Hz at 0.5: 0.0065 a sample at its steepest. A cut mid-wave would be up to 1.
        val x = FloatArray(48_000) { (0.5 * sin(2 * PI * 100 * it / rate)).toFloat() }
        val rig = Rig(player(clip(x)))
        val p = rig.player
        p.setLoop(1000, 9_113)
        val out = mutableListOf<Float>()
        fun run(frames: Int) { out += rig.left(frames).toList() }
        p.play(); run(20_000)
        p.seek(3_317); run(1500)
        p.pause(); run(1000)
        p.seek(5_130); p.play(); run(1500)
        p.seek(20_001); run(1000)
        p.pause(); run(600)
        assertTrue(steepest(out.toFloatArray()) < 0.02f, "a jump of ${steepest(out.toFloatArray())}")
    }

    @Test
    fun aJumpNeverAddsUpToMoreThanTheRecording() {
        if (!available()) return
        val rig = Rig(player(clip(FloatArray(20_000) { 0.5f })))
        val p = rig.player
        p.setLoop(0, 3000)
        p.play()
        val out = rig.left(7000).toMutableList()
        p.seek(0); out += rig.left(700).toList()
        p.pause(); out += rig.left(100).toList()
        p.seek(0); p.play(); out += rig.left(700).toList()
        assertTrue(out.max() <= 0.5f + 1e-5f, "the two sides of a jump added up to ${out.max()}")
    }

    @Test
    fun eachTrackHasItsStripOnOneTransport() {
        if (!available()) return
        val voice = noise(3000, 1)
        val band = noise(5000, 2)
        val rig = Rig(player(clip(voice), clip(band)))
        assertEquals(5000L, rig.player.length)
        rig.engine.setMuted(0, true)
        rig.player.play()
        assertContentEquals(band, rig.left(5000))

        rig.engine.setMuted(0, false)
        rig.engine.setGain(1, 0.5f)
        rig.player.play()
        val both = rig.left(5000)
        assertTrue(both.indices.all { abs(both[it] - (voice.getOrElse(it) { 0f } + 0.5f * band[it])) < 1e-6f })
    }

    /** What the preview is for: it sounds as the export will. */
    @Test
    fun aPreviewThroughAChainIsTheExport() {
        if (!available()) return
        val chain = EffectChain(
            EffectStep(BuiltInEffect.EQ, mapOf(EqParam.LOW_CUT_HZ to 90f)),
            EffectStep(BuiltInEffect.COMPRESSOR),
            EffectStep(BuiltInEffect.DE_ESSER),
            EffectStep(BuiltInEffect.REVERB),
            EffectStep(BuiltInEffect.LIMITER),
        )
        val recording = clip(noise(20_000))
        val rig = Rig(player(recording))
        assertTrue(rig.engine.setInsert(0, 0, chain))
        rig.player.play()
        val (heardL, heardR) = rig.render(24_000) // and the reverb's tail

        val l = FloatArray(24_000)
        val r = FloatArray(24_000)
        assertEquals(20_000, recording.read(0, l, r))
        OfflineEffect.create(chain, rate).use { it.process(l, r) }
        assertContentEquals(l, heardL)
        assertContentEquals(r, heardR)
        assertTrue(heardL.drop(21_000).any { it != 0f }, "the tail was cut off")
    }

    @Test
    fun aClipIsWrittenAndReadInPieces() {
        if (!available()) return
        val left = noise(1000, 1)
        val right = noise(1000, 2)
        val stereo = AudioClip(1000).tracked()
        for (at in 0 until 1000 step 300) {
            val end = minOf(at + 300, 1000)
            stereo.write(at.toLong(), left.copyOfRange(at, end), right.copyOfRange(at, end))
        }
        val l = FloatArray(400)
        val r = FloatArray(400)
        assertEquals(400, stereo.read(500, l, r))
        assertContentEquals(left.copyOfRange(500, 900), l)
        assertContentEquals(right.copyOfRange(500, 900), r)
        assertEquals(100, stereo.read(900, l, r))
        assertEquals(0, stereo.read(1000, l, r))
        assertFailsWith<IllegalArgumentException> { stereo.write(900, left, count = 101) }
        assertFailsWith<IllegalArgumentException> { stereo.write(-1, left, count = 10) }

        val mono = AudioClip(10, channels = 1).tracked()
        mono.write(0, FloatArray(10) { 0.2f }, FloatArray(10) { 0.6f })
        assertEquals(10, mono.read(0, l))
        assertTrue(l.take(10).all { abs(it - 0.4f) < 1e-6f })
    }

    @Test
    fun whoeverClosesFirstNothingBreaks() {
        if (!available()) return
        val x = noise(4000)
        val clip = clip(x)
        val player = player(clip)
        val rig = Rig(player)
        player.play()
        clip.close()
        player.close()
        assertContentEquals(x, rig.left(4000), "the engine lost its recording")
        assertFailsWith<IllegalStateException> { player.play() }
        assertFailsWith<IllegalStateException> { clip.read(0, FloatArray(1)) }
    }

    @Test
    fun aPlayerHasOneEngineAtATime() {
        if (!available()) return
        val player = player(clip(noise(1000)))
        val first = PlaybackEngine.create(player)
        assertFailsWith<PlaybackException> { PlaybackEngine.create(player) }
        first.close()
        PlaybackEngine.create(player).close()
    }

    @Test
    fun itRefusesWhatItCannotDo() {
        if (!available()) return
        assertFailsWith<IllegalArgumentException> { AudioClip(0) }
        assertFailsWith<IllegalArgumentException> { AudioClip(10, channels = 3) }
        assertFailsWith<IllegalArgumentException> { AudioClip(Long.MAX_VALUE) }
        assertFailsWith<IllegalArgumentException> { TrackPlayer(rate, tracks = 33) }
        assertFailsWith<IllegalArgumentException> { TrackPlayer(0.0) }
        val player = TrackPlayer(rate).tracked()
        assertFailsWith<IllegalArgumentException> { player.setTrack(1, null) }
        assertFailsWith<IllegalArgumentException> { player.setLoop(100, 100) }
        assertFailsWith<IllegalArgumentException> { player.setLoop(0, fade - 1L) }
        // Nothing to play: it says so rather than pretending to.
        val rig = Rig(player)
        player.play()
        assertTrue(rig.left(512).all { it == 0f })
        assertFalse(player.isPlaying)
    }
}
