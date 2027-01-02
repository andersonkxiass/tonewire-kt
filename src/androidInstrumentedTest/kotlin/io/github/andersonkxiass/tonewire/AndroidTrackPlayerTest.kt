// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.runner.RunWith
import kotlin.math.PI
import kotlin.math.sin
import kotlin.test.AfterTest
import kotlin.test.BeforeTest
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** Recordings out of a phone's own output, read back from the engine's meters and the player's clock. */
@RunWith(AndroidJUnit4::class)
class AndroidTrackPlayerTest {

    private val rate = 48_000.0
    private lateinit var clip: AudioClip
    private lateinit var player: TrackPlayer
    private lateinit var engine: PlaybackEngine

    private val tone = FloatArray(96_000) { (0.25 * sin(2 * PI * 440 * it / rate)).toFloat() }

    @BeforeTest
    fun setUp() {
        clip = AudioClip(tone.size.toLong(), channels = 1)
        clip.write(0, tone)
        player = TrackPlayer(rate)
        player.setTrack(0, clip)
        engine = PlaybackEngine.create(player)
        engine.start()
    }

    @AfterTest
    fun tearDown() {
        engine.close()
        player.close()
        clip.close()
    }

    /** Waits for [condition] rather than for a time: an emulator's output runs unevenly. */
    private fun eventually(what: String, condition: () -> Boolean) {
        val deadline = System.nanoTime() + 5_000_000_000
        while (!condition()) {
            assertTrue(System.nanoTime() < deadline, "never happened: $what (at ${player.position})")
            Thread.sleep(5)
        }
    }

    @Test
    fun aRecordingPlaysPausesAndResumes() {
        player.play()
        eventually("it sounds") { engine.peak(0) > 0.2f }
        eventually("it moves") { player.position > 9_600 }

        player.pause()
        eventually("it falls silent") { engine.peak(0) == 0f }
        val paused = player.position
        Thread.sleep(150)
        assertEquals(paused, player.position, "it moved while paused")
        assertFalse(player.isPlaying)

        player.play()
        eventually("it goes on") { player.position > paused }
    }

    @Test
    fun itSeeksLoopsAndEnds() {
        player.setLoop(48_000, 52_800)
        player.seek(47_000)
        player.play()
        var last = 0L
        eventually("it goes round") { player.position.let { now -> (now < last).also { last = now } } }
        assertTrue(player.position in 47_000..52_800)

        player.clearLoop()
        player.seek(90_000)
        eventually("it ends") { !player.isPlaying }
        assertEquals(96_000L, player.position)
    }

    @Test
    fun itPlaysThroughAChain() {
        val limiter = EffectStep(BuiltInEffect.LIMITER, mapOf(LimiterParam.CEILING_DB to -24f))
        assertTrue(engine.setInsert(0, 0, EffectChain(EffectStep(BuiltInEffect.EQ), limiter)))
        player.play()
        eventually("the limiter holds it at -24 dB (0.063)") { engine.peak(0) in 0.055f..0.064f }
    }

    @Test
    fun clipsKeepWhatIsWritten() {
        AudioClip(5_000).use { stereo ->
            val left = tone.copyOf(5_000)
            val right = FloatArray(5_000) { -left[it] }
            stereo.write(0, left, right)
            val l = FloatArray(5_000)
            val r = FloatArray(5_000)
            assertEquals(3_000, stereo.read(2_000, l, r))
            assertContentEquals(left.copyOfRange(2_000, 5_000), l.copyOf(3_000))
            assertContentEquals(right.copyOfRange(2_000, 5_000), r.copyOf(3_000))
        }
        assertFailsWith<IllegalArgumentException> { AudioClip(Long.MAX_VALUE) }
        assertFailsWith<PlaybackException> { PlaybackEngine.create(player) }
    }
}
