// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer
import java.io.File
import kotlin.math.abs
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

/**
 * The playback engine, rendered offline against a stand-in synth
 * (native/testdata/tonewire_test_synth.c) that writes a constant velocity/127*0.5 into a
 * channel's pair while a note is held: so a level, a sample position, a fader and a pan
 * law can be checked exactly. Plugins are the CLAP fixtures in native/testdata.
 *
 * Only [deviceRunsAndRefusesOfflineRendering] opens a device, and it plays silence.
 */
class PlaybackTest {

    private val synthFile = File("native/testdata/libtonewire_test_synth.dylib").absoluteFile
    private val synthLib: TestSynthLib? by lazy {
        if (synthFile.exists()) Native.load(synthFile.path, TestSynthLib::class.java) else null
    }

    private val opened = mutableListOf<AutoCloseable>()
    private var synth: Pointer? = null

    @AfterTest
    fun tearDown() {
        opened.asReversed().forEach { it.close() }
        synth?.let { synthLib?.test_synth_destroy(it) }
        ClapPlugins.setSearchPath(null)
    }

    private fun available(): Boolean {
        if (!PlaybackEngine.isAvailable) {
            println("[skip] no audio engine library for this platform")
            return false
        }
        // Committed beside the sources; if it is gone, rebuild it rather than pass vacuously.
        assertNotNull(synthLib, "missing $synthFile: run native/build-test-synth-macos.sh")
        return true
    }

    private fun engine(channels: Int = 4, fxPairs: Int = 0, capacity: Int = 512): PlaybackEngine {
        val s = synthLib!!.test_synth_create()!!
        synth = s
        return PlaybackEngine.create(
            FluidSynthRef(Pointer.nativeValue(s), synthFile.path),
            channels = channels,
            fxPairs = fxPairs,
            sampleRate = 48000.0,
            blockCapacity = capacity,
        ).also { opened += it }
    }

    private fun PlaybackEngine.offline(maxFrames: Int = blockCapacity) = OfflineRender(maxFrames).also { opened += it }

    private fun PlaybackEngine.at(time: Long, vararg messages: Int) {
        assertEquals(messages.size, schedule(LongArray(messages.size) { time }, messages))
    }

    private fun assertAll(expected: Float, actual: FloatArray, what: String) =
        assertTrue(actual.all { abs(it - expected) < 1e-6f }, "$what: expected $expected, got ${actual.toSet()}")

    @Test
    fun midiEventsPackTypeChannelAndData() {
        assertEquals(0x01024064, MidiEvent.noteOn(2, 64, 100))
        assertEquals(0x00034000, MidiEvent.noteOff(3, 64))
        assertEquals(0x02000740, MidiEvent.controlChange(0, 7, 64))
        // 14 bits, low seven first: 0x3039 = 12345 -> lsb 0x39, msb 0x60.
        assertEquals(0x03013960, MidiEvent.pitchBend(1, 12345))
        assertEquals(0x04090000, MidiEvent.allNotesOff(9))
        assertEquals(MidiEvent.PITCH_BEND, MidiEvent.typeOf(MidiEvent.pitchBend(5, 0)))
        assertEquals(5, MidiEvent.channelOf(MidiEvent.pitchBend(5, 0)))
    }

    @Test
    fun refusesWhatItCannotUse() {
        if (!available()) return
        val s = synthLib!!.test_synth_create()!!
        synth = s
        assertFailsWith<PlaybackException> {
            PlaybackEngine.create(FluidSynthRef(Pointer.nativeValue(s), "/nonexistent/libfluidsynth.dylib"))
        }
        // A library without the FluidSynth names.
        assertFailsWith<PlaybackException> {
            PlaybackEngine.create(FluidSynthRef(Pointer.nativeValue(s), NativeBundle.engineLibrary()!!.path))
        }
        assertFailsWith<IllegalArgumentException> { FluidSynthRef(0L) }
        assertFailsWith<IllegalArgumentException> {
            PlaybackEngine.create(FluidSynthRef(Pointer.nativeValue(s), synthFile.path), channels = 33)
        }
    }

    @Test
    fun aNoteLandsOnItsSample() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        assertEquals(0L, engine.samplePosition)

        engine.at(100, MidiEvent.noteOn(0, 60, 127))
        engine.at(300, MidiEvent.noteOff(0, 60))
        render.render(512)

        val left = render.masterLeft(512)
        assertAll(0f, left.copyOfRange(0, 100), "before the note")
        assertAll(0.5f, left.copyOfRange(100, 300), "while it is held")
        assertAll(0f, left.copyOfRange(300, 512), "after it is released")
        assertEquals(512L, engine.samplePosition)
        assertEquals(0L, engine.lateEvents)
    }

    @Test
    fun aSentNotePlaysFromTheTopOfTheNextBlockAndIsNotLate() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        render.render(256)

        assertTrue(engine.send(MidiEvent.noteOn(0, 60, 127)))
        render.render(256)
        assertAll(0.5f, render.masterLeft(256), "a note sent now sounds from the first sample")

        assertEquals(1, engine.send(intArrayOf(MidiEvent.noteOff(0, 60), MidiEvent.noteOn(0, 62, 127)), 1))
        render.render(256)
        assertAll(0f, render.masterLeft(256), "only the first of the two was sent")
        assertEquals(0L, engine.lateEvents, "sending is not scheduling: nothing was late")
    }

    @Test
    fun anEventQueuedTooLateIsPlayedAtOnceAndCounted() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        render.render(256)

        engine.at(10, MidiEvent.noteOn(0, 60, 127))
        render.render(256)

        assertAll(0.5f, render.masterLeft(256), "the late note, from the first sample of the block")
        assertEquals(1L, engine.lateEvents)
    }

    @Test
    fun clearedEventsNeverPlay() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        engine.at(10, MidiEvent.noteOn(0, 60, 127))
        engine.clearScheduled()
        render.render(256)
        assertAll(0f, render.masterLeft(256), "nothing")
    }

    @Test
    fun controlBendAndAllNotesOffReachTheSynth() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        val lib = synthLib!!

        engine.at(0, MidiEvent.controlChange(1, 7, 100), MidiEvent.pitchBend(1, 12345), MidiEvent.noteOn(1, 60, 127))
        engine.at(64, MidiEvent.allNotesOff(1))
        render.render(128)

        assertEquals(1, lib.test_synth_controls(synth!!, 1))
        assertEquals(12345, lib.test_synth_bend(synth!!, 1))
        assertEquals(1, lib.test_synth_all_notes_off(synth!!, 1))
        assertAll(0f, render.masterLeft(128).copyOfRange(64, 128), "after all notes off")
    }

    @Test
    fun fadersPanMuteSoloAndMaster() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        engine.at(0, MidiEvent.noteOn(0, 60, 127), MidiEvent.noteOn(1, 60, 127))

        engine.setGain(0, 0.5f)
        engine.setPan(1, -1f)
        render.render(64)
        // 0.25 from channel 0 on both sides; channel 1 panned hard left.
        assertAll(0.75f, render.masterLeft(64), "left")
        assertAll(0.25f, render.masterRight(64), "right")
        assertEquals(0.5f, engine.peak(1), 1e-6f)
        assertEquals(0.75f, engine.masterPeak, 1e-6f)

        engine.setSoloed(1, true)
        render.render(64)
        assertAll(0f, render.masterRight(64), "only the soloed strip, which is panned away")
        engine.setSoloed(1, false)

        engine.setMuted(0, true)
        engine.masterGain = 2f
        render.render(64)
        assertAll(1f, render.masterLeft(64), "channel 1 alone, doubled")
        assertEquals(2f, engine.masterGain)

        engine.clearMeters()
        assertEquals(0f, engine.masterPeak)
    }

    @Test
    fun stemsAddUpToTheMix() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        engine.at(0, MidiEvent.noteOn(0, 60, 127), MidiEvent.noteOn(2, 60, 64))
        engine.setGain(2, 0.8f)
        render.render(128)

        val sum = FloatArray(128)
        for (strip in 0 until engine.strips) {
            render.stemLeft(strip, 128).forEachIndexed { i, v -> sum[i] += v }
        }
        val master = render.masterLeft(128)
        assertTrue(sum.indices.all { abs(sum[it] - master[it]) < 1e-6f }, "stems sum to the master")
        assertAll(0f, render.stemLeft(1, 128), "a silent channel's stem")
    }

    @Test
    fun aBuiltInInsertChangesItsStripOnly() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        engine.at(0, MidiEvent.noteOn(0, 60, 127), MidiEvent.noteOn(1, 60, 127))

        assertTrue(PlaybackEngine.insertSlots >= 1)
        assertTrue(engine.setInsert(0, 0, BuiltInEffect.DELAY))
        assertTrue(engine.setInsertParam(0, 0, DelayParam.MIX, 1f))
        render.render(256)
        assertTrue(engine.isOccupied(PluginSlot.Insert(0, 0)))
        assertFalse(render.stemLeft(0, 256).all { it == 0.5f }, "the delay changed strip 0")
        assertAll(0.5f, render.stemLeft(1, 256), "strip 1 untouched")

        assertTrue(engine.setInsert(0, 0, null))
        render.render(16)
        assertFalse(engine.isOccupied(PluginSlot.Insert(0, 0)))
        assertNull(engine.saveState(PluginSlot.Insert(0, 0)))
        assertFalse(engine.setInsert(0, 99, BuiltInEffect.DELAY), "a slot that does not exist")
    }

    @Test
    fun anAmpCaptureIsAnInsert() {
        if (!available()) return
        val engine = engine()
        val render = engine.offline()
        engine.at(0, MidiEvent.noteOn(0, 60, 127))
        val capture = File("native/testdata/nam/wavenet.nam").absolutePath
        assertTrue(engine.setInsertPlugin(0, 0, "nam:$capture"))
        render.render(512)
        assertTrue(engine.isOccupied(PluginSlot.Insert(0, 0)))
        assertFalse(render.stemLeft(0, 512).all { it == 0.5f }, "the capture changed the strip")
        assertFalse(engine.setInsertPlugin(0, 1, "nam:/no/such/capture.nam"))
        assertFalse(engine.setInstrument(1, "nam:$capture"), "a capture takes no notes")
    }

    @Test
    fun aClapInsertOnTheMaster() {
        if (!available()) return
        ClapPlugins.setSearchPath(File("native/testdata").absolutePath)
        val engine = engine()
        val render = engine.offline()
        engine.at(0, MidiEvent.noteOn(0, 60, 127))

        val master = PluginSlot.Insert(PlaybackEngine.MASTER, 0)
        assertTrue(engine.setInsertPlugin(PlaybackEngine.MASTER, 0, GAIN_ID))
        assertTrue(engine.setInsertParam(PlaybackEngine.MASTER, 0, 0, 0.5f))
        render.render(256)
        assertAll(0.5f, render.stemLeft(0, 256), "the strip, before the master's insert")
        assertAll(0.25f, render.masterLeft(256).copyOfRange(128, 256), "the master, halved")

        assertTrue(engine.isOccupied(master))
        assertTrue(engine.hasEditor(master), "the fixture advertises a GUI")
        assertNull(engine.health(master), "hosted in this process")

        assertFalse(engine.setInsertPlugin(0, 0, "no.such.plugin"))
    }

    @Test
    fun aMultiOutputInstrumentGetsAStripPerBus() {
        if (!available()) return
        ClapPlugins.setSearchPath(File("native/testdata").absolutePath)
        val engine = engine(channels = 4)
        val render = engine.offline()

        assertFalse(engine.setInstrument(0, GAIN_ID), "an effect takes no notes")
        assertTrue(engine.setInstrument(0, MULTI_ID))
        render.render(16) // the instrument reaches the audio thread

        val buses = engine.instrumentBuses(0)
        assertEquals(3, buses.size)
        assertEquals(0, buses[0], "bus 0 is the channel itself")
        assertTrue(buses.drop(1).all { it >= engine.channels }, "the rest come from the pool: $buses")
        assertEquals("Bus 2", engine.instrumentBusName(0, 1))
        assertTrue(engine.instrumentBuses(1).isEmpty())

        engine.at(engine.samplePosition, MidiEvent.noteOn(0, 60, 127))
        render.render(256)
        buses.forEachIndexed { bus, strip ->
            assertAll(0.1f * (bus + 1), render.stemLeft(strip, 256), "bus $bus on strip $strip")
        }
        assertEquals(0, synthLib!!.test_synth_controls(synth!!, 0), "the synth heard nothing")

        engine.allNotesOff(0)
        render.render(256)
        assertAll(0f, render.masterLeft(256).copyOfRange(128, 256), "released")

        assertTrue(engine.setInstrument(0, null))
        render.render(16)
        assertTrue(engine.instrumentBuses(0).isEmpty())
    }

    @Test
    fun deviceRunsAndRefusesOfflineRendering() {
        if (!available()) return
        val engine = engine(capacity = 4096)
        val render = engine.offline(512)
        try {
            engine.start()
        } catch (e: PlaybackException) {
            println("[skip] no output device: ${e.message}")
            return
        }
        assertTrue(engine.isRunning)
        Thread.sleep(300)
        assertTrue(engine.samplePosition > 0, "the device is pulling blocks")
        assertNotNull(engine.latencyMillis)
        assertFailsWith<IllegalStateException> { render.render(64) }
        engine.stop()
        assertFalse(engine.isRunning)
        render.render(64)
    }

    @Test
    fun aClosedEngineSaysSo() {
        if (!available()) return
        val engine = engine()
        engine.close()
        engine.close()
        assertFailsWith<IllegalStateException> { engine.samplePosition }
    }

    @Test
    fun vst3ScanDoesNotThrow() {
        if (!available()) return
        val found = Vst3Plugins.scan()
        found.forEach { println("[vst3] $it") }
        assertTrue(found.all { it.id.startsWith(Vst3Plugins.PREFIX) })
    }

    private companion object {
        const val GAIN_ID = "io.github.andersonkxiass.tonewire.test.gain"
        const val MULTI_ID = "io.github.andersonkxiass.tonewire.test.multi"
    }

    /**
     * Headphones pulled from a Mac's jack take their device with them, and the stream can
     * be left started with nothing calling back: the clock stopped, and every play after a
     * no-op on an engine that thought it was running. The device notices and reopens the
     * default output.
     */
    @Test
    fun anOutputThatDiesUnderARunningStreamIsOpenedAgain() {
        val engine = engine(capacity = 4096)
        try {
            engine.start()
        } catch (e: PlaybackException) {
            println("[skip] no output device: ${e.message}")
            return
        }
        val native = NativeBundle.engineLibrary()!!.let { Native.load(it.absolutePath, DeviceTestLib::class.java) }
        val handle = PlaybackEngine::class.java.getDeclaredField("handle").apply { isAccessible = true }.get(engine) as Pointer
        Thread.sleep(300)
        assertTrue(engine.samplePosition > 0, "the device is pulling blocks")

        native.tonewire_engine_test_stall_output(handle)
        Thread.sleep(150)
        val frozen = engine.samplePosition
        Thread.sleep(300)
        assertEquals(frozen, engine.samplePosition, "the staged stall stops the clock, as the dead device did")

        val deadline = System.currentTimeMillis() + 4000
        while (engine.samplePosition == frozen && System.currentTimeMillis() < deadline) Thread.sleep(50)
        assertTrue(engine.samplePosition > frozen, "the clock runs again once the output is reopened")
        assertEquals(1, native.tonewire_engine_output_recoveries(handle))
        assertTrue(engine.isRunning)

        // And a pause and play after it go on as before.
        engine.stop()
        engine.start()
        val resumed = engine.samplePosition
        Thread.sleep(300)
        assertTrue(engine.samplePosition > resumed)
        engine.stop()
    }

    @Suppress("FunctionName")
    internal interface DeviceTestLib : com.sun.jna.Library {
        fun tonewire_engine_test_stall_output(handle: Pointer)
        fun tonewire_engine_output_recoveries(handle: Pointer): Int
    }
}

@Suppress("FunctionName")
internal interface TestSynthLib : Library {
    fun test_synth_create(): Pointer?
    fun test_synth_destroy(synth: Pointer)
    fun test_synth_controls(synth: Pointer, chan: Int): Int
    fun test_synth_bend(synth: Pointer, chan: Int): Int
    fun test_synth_all_notes_off(synth: Pointer, chan: Int): Int
}
