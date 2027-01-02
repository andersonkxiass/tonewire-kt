// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.runner.RunWith
import java.io.File
import kotlin.test.AfterTest
import kotlin.test.BeforeTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * tonewire on a phone, for real: FluidLite renders a SoundFont, the engine mixes it, Oboe
 * plays it out of the device. Each test reads the engine's own meters and clock, so
 * "the note sounded" means the strip measured it, not that nothing threw.
 */
@RunWith(AndroidJUnit4::class)
class AndroidPlaybackTest {

    private companion object {
        /**
         * -100 dB. Silence from FluidLite is not zero: its reverb adds a constant offset of
         * about 1e-8 (-160 dB) to keep its filters out of denormal numbers.
         */
        const val SILENCE = 1e-5f
    }

    private lateinit var synth: FluidLiteSynth
    private lateinit var engine: PlaybackEngine
    private lateinit var bank: File

    @BeforeTest
    fun setUp() {
        assertTrue(PlaybackEngine.isAvailable, "libtonewire.so did not load")
        val cache = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        bank = SineSoundFont.write(File(cache, "sine.sf2"))
        synth = FluidLiteSynth.create(sampleRate = 48_000.0)
        assertTrue(synth.load(bank.absolutePath), "FluidLite would not load the sine bank")
        synth.setGain(1.0f)
        engine = PlaybackEngine.create(synth, sampleRate = 48_000.0)
        engine.start()
    }

    @AfterTest
    fun tearDown() {
        engine.close()
        synth.close()
    }

    @Test
    fun theOutputRunsAndReportsItsLatency() {
        val before = engine.samplePosition
        Thread.sleep(300)
        val after = engine.samplePosition
        // 300 ms at 48 kHz is 14,400 frames; allow for the stream warming up.
        assertTrue(after - before in 9_600..19_200, "clock moved ${after - before} frames in 300 ms")
        val latency = assertNotNull(engine.latencyMillis, "no latency, measured or estimated")
        assertTrue(latency in 1.0..250.0, "latency $latency ms")
        assertEquals(0, engine.xruns)
    }

    @Test
    fun aNoteSentNowSoundsAndStops() {
        Thread.sleep(100)
        engine.clearMeters()
        Thread.sleep(50)
        assertTrue(engine.peak(0) < SILENCE, "not silent before any note: ${engine.peak(0)}")

        assertTrue(engine.send(MidiEvent.noteOn(0, 69, 120)))
        Thread.sleep(250)
        val peak = engine.peak(0)
        assertTrue(peak > 0.05f, "the note did not reach strip 0 (peak $peak)")
        assertTrue(synth.activeVoices > 0, "FluidLite has no voice sounding")

        assertTrue(engine.send(MidiEvent.noteOff(0, 69)))
        Thread.sleep(1_500) // the release
        engine.clearMeters()
        Thread.sleep(100)
        assertTrue(engine.peak(0) < SILENCE, "still sounding after note-off: ${engine.peak(0)}")
        assertEquals(0, synth.droppedMessages)
    }

    @Test
    fun aScheduledNoteWaitsForItsFrame() {
        Thread.sleep(100)
        val at = engine.samplePosition + 24_000 // half a second ahead
        assertEquals(1, engine.schedule(longArrayOf(at), intArrayOf(MidiEvent.noteOn(3, 69, 120))))

        Thread.sleep(200)
        engine.clearMeters()
        Thread.sleep(50)
        assertTrue(engine.peak(0) < SILENCE, "the note played before its frame: ${engine.peak(0)}")

        Thread.sleep(600)
        assertTrue(engine.peak(0) > 0.05f, "the scheduled note never played")
        assertEquals(0L, engine.lateEvents)
        engine.send(MidiEvent.allNotesOff(3))
    }

    @Test
    fun loadingWhilePlayingKeepsTheMidiThatArrives() {
        Thread.sleep(100)
        val second = SineSoundFont.write(File(bank.parentFile, "sine-2.sf2"))
        val loader = Thread { assertTrue(synth.load(second.absolutePath, bank = 0, program = 0)) }
        loader.start()
        engine.send(MidiEvent.programChange(0, 0, 0))
        engine.send(MidiEvent.noteOn(0, 69, 120))
        loader.join()
        Thread.sleep(250)
        assertTrue(engine.peak(0) > 0.05f, "the note sent during the load was lost")
        assertEquals(0, synth.droppedMessages)
        engine.send(MidiEvent.allNotesOff(0))
    }

    @Test
    fun stoppingAndStartingAgainCarriesOn() {
        Thread.sleep(150)
        engine.stop()
        val stopped = engine.samplePosition
        Thread.sleep(150)
        assertEquals(stopped, engine.samplePosition, "the clock ran while stopped")
        engine.start()
        Thread.sleep(200)
        assertTrue(engine.samplePosition > stopped + 4_800, "the clock did not resume")
    }

    @Test
    fun theMasterFaderAndABuiltInInsertWork() {
        engine.masterGain = 0.5f
        assertEquals(0.5f, engine.masterGain)
        assertTrue(engine.setInsert(0, 0, BuiltInEffect.REVERB))
        assertTrue(engine.setInsert(PlaybackEngine.MASTER, 0, BuiltInEffect.DELAY))
        engine.send(MidiEvent.noteOn(0, 69, 120))
        Thread.sleep(250)
        assertTrue(engine.masterPeak > 0.0f)
        assertTrue(engine.setInsert(0, 0, null))
        engine.send(MidiEvent.allNotesOff(0))
    }

    @Test
    fun aChainGoesInAnInsertAndItsKnobsWork() {
        val chain = EffectChain(EffectStep(BuiltInEffect.EQ), EffectStep(BuiltInEffect.LIMITER))
        assertTrue(engine.setInsert(0, 0, chain))
        engine.send(MidiEvent.noteOn(0, 69, 120))
        Thread.sleep(250)
        assertTrue(engine.peak(0) > 0.05f, "the note did not get through the chain (peak ${engine.peak(0)})")

        assertTrue(engine.setInsertParam(0, 0, EffectChain.param(1, LimiterParam.CEILING_DB), -24f))
        assertTrue(engine.setInsertParam(0, 0, EffectChain.param(1, LimiterParam.GAIN_DB), 24f))
        Thread.sleep(200)
        engine.clearMeters()
        Thread.sleep(100)
        val peak = engine.peak(0)
        assertTrue(peak in 0.05f..0.064f, "the ceiling of -24 dB (0.063) is not where the peak is: $peak")
        engine.send(MidiEvent.allNotesOff(0))
    }
}
