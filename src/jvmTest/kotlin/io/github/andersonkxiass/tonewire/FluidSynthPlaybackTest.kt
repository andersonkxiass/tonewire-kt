// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer
import java.io.File
import kotlin.math.abs
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/**
 * The engine driving a real FluidSynth through a real SoundFont: what [PlaybackTest]'s
 * stand-in synth cannot show, that the addresses and the per-channel audio groups line up
 * with the library the engine is meant for.
 *
 * tonewire ships neither, so this runs only when pointed at both:
 *
 *     ./gradlew test -Dtonewire.test.fluidsynth=/path/libfluidsynth.dylib \
 *                    -Dtonewire.test.soundfont=/path/bank.sf2
 */
class FluidSynthPlaybackTest {

    @Test
    fun aRealSynthPlaysOnItsOwnStrip() {
        val libraryPath = System.getProperty("tonewire.test.fluidsynth")
        val soundfont = System.getProperty("tonewire.test.soundfont")
        if (!PlaybackEngine.isAvailable || libraryPath.isNullOrBlank() || soundfont.isNullOrBlank()) {
            println("[skip] set tonewire.test.fluidsynth and tonewire.test.soundfont to run against FluidSynth")
            return
        }
        val fluid = Native.load(libraryPath, Fluid::class.java)
        val channels = 16
        val settings = fluid.new_fluid_settings()
        fluid.fluid_settings_setnum(settings, "synth.sample-rate", 44100.0)
        fluid.fluid_settings_setint(settings, "synth.audio-groups", channels)
        fluid.fluid_settings_setint(settings, "synth.audio-channels", channels)
        val synth = fluid.new_fluid_synth(settings)
        try {
            assertTrue(fluid.fluid_synth_sfload(synth, File(soundfont).absolutePath, 1) >= 0, "soundfont loads")
            fluid.fluid_synth_program_change(synth, 3, 0) // a piano on channel 3

            PlaybackEngine.create(FluidSynthRef(Pointer.nativeValue(synth), libraryPath), channels = channels).use { engine ->
                engine.OfflineRender(1024).use { render ->
                    engine.schedule(longArrayOf(2048), intArrayOf(MidiEvent.noteOn(3, 60, 110)))

                    var before = 0f
                    var after = 0f
                    var elsewhere = 0f
                    repeat(8) { block ->
                        render.render(1024)
                        val stem = render.stemLeft(3, 1024)
                        val loudest = stem.maxOf { abs(it) }
                        if (block < 2) before = maxOf(before, loudest) else after = maxOf(after, loudest)
                        for (strip in 0 until channels) {
                            if (strip != 3) elsewhere = maxOf(elsewhere, render.stemLeft(strip, 1024).maxOf { abs(it) })
                        }
                    }
                    println("[fluidsynth] channel 3 before ${before}, after ${after}, other strips $elsewhere")
                    assertEquals(0f, before, "silent before the note")
                    assertTrue(after > 0.01f, "the piano sounds after it: $after")
                    assertEquals(0f, elsewhere, "and only on its own strip")
                }
            }
        } finally {
            fluid.delete_fluid_synth(synth)
            fluid.delete_fluid_settings(settings)
        }
    }

    @Suppress("FunctionName")
    private interface Fluid : Library {
        fun new_fluid_settings(): Pointer
        fun delete_fluid_settings(settings: Pointer)
        fun fluid_settings_setnum(settings: Pointer, name: String, value: Double): Int
        fun fluid_settings_setint(settings: Pointer, name: String, value: Int): Int
        fun new_fluid_synth(settings: Pointer): Pointer
        fun delete_fluid_synth(synth: Pointer)
        fun fluid_synth_sfload(synth: Pointer, filename: String, resetPresets: Int): Int
        fun fluid_synth_program_change(synth: Pointer, channel: Int, program: Int): Int
    }
}
