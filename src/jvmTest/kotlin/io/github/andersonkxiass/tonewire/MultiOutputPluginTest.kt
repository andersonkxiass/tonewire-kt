// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import kotlin.math.abs
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * A plugin with more than one output bus — a drum instrument with a bus per drum being the
 * case that matters.
 *
 * The fixture emits a constant per bus (0.1, 0.2, 0.3) so the question a host actually has
 * to answer — *which bus went where* — has an exact answer rather than a plausible one.
 */
class MultiOutputPluginTest {

    private val gainId = "io.github.andersonkxiass.tonewire.test.gain"
    private val multiId = "io.github.andersonkxiass.tonewire.test.multi"

    private fun lib() = nativeHostLib()

    @AfterTest
    fun restoreSearchPath() {
        ClapPlugins.setSearchPath(null)
    }

    @Test
    fun aPluginIsAskedHowManyOutputsItHasRatherThanAssumedToHaveOne() {
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(fixtureDir() ?: return)

        val multi = lib.tonewire_clap_create_instrument(multiId, 44100.0, 512)
        assertNotNull(multi, "the multi-output fixture would not load")
        try {
            assertEquals(3, lib.tonewire_effect_output_pairs(multi), "the buses were not read")
        } finally {
            lib.tonewire_effect_destroy(multi)
        }
    }

    @Test
    fun anOrdinaryPluginStillReportsOneBus() {
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(fixtureDir() ?: return)

        val gain = lib.tonewire_clap_create(gainId, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            // Nothing about a single-bus plugin changed, and this is what says so — the
            // whole built-in effect chain runs through the same path.
            assertEquals(1, lib.tonewire_effect_output_pairs(gain))
        } finally {
            lib.tonewire_effect_destroy(gain)
        }
    }

    @Test
    fun askingForOneBusOfSeveralGivesTheMainOneAndDiscardsTheRest() {
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(fixtureDir() ?: return)

        val multi = lib.tonewire_clap_create_instrument(multiId, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            val left = FloatArray(256)
            val right = FloatArray(256)
            lib.tonewire_clap_note_on(multi, 0, 60, 100)
            lib.tonewire_effect_process(multi, left, right, left.size)

            // Bus 0 emits 0.1; buses 1 and 2 emit 0.2 and 0.3 into scratch and are dropped.
            // A host that handed the plugin one buffer for three declared ports would be
            // inviting it to write past the end of the only one it was given.
            assertTrue(
                left.all { abs(it - 0.1f) < 1e-6f },
                "the main bus should arrive untouched, got ${left[0]}",
            )
            assertTrue(right.all { abs(it - 0.1f) < 1e-6f }, "right channel differed")
        } finally {
            lib.tonewire_effect_destroy(multi)
        }
    }

    @Test
    fun theExtraBusesAreRenderedRatherThanLeftUnwritten() {
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(fixtureDir() ?: return)

        val multi = lib.tonewire_clap_create_instrument(multiId, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            // Two hundred blocks through the scratch path. The point is that it survives
            // them: a plugin writing into buffers the host forgot to provide would not.
            val left = FloatArray(512)
            val right = FloatArray(512)
            lib.tonewire_clap_note_on(multi, 0, 60, 100)
            repeat(200) { lib.tonewire_effect_process(multi, left, right, left.size) }

            assertTrue(left.all { abs(it - 0.1f) < 1e-6f }, "the main bus stopped being right")
        } finally {
            lib.tonewire_effect_destroy(multi)
        }
    }

    @Test
    fun anInstrumentWithManyBusesStillAnswersNotes() {
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(fixtureDir() ?: return)

        val multi = lib.tonewire_clap_create_instrument(multiId, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            val left = FloatArray(256)
            val right = FloatArray(256)

            lib.tonewire_effect_process(multi, left, right, left.size)
            assertTrue(left.all { abs(it) < 1e-6f }, "silent before it is played")

            lib.tonewire_clap_note_on(multi, 0, 60, 100)
            lib.tonewire_effect_process(multi, left, right, left.size)
            assertTrue(left.all { abs(it - 0.1f) < 1e-6f }, "the note never sounded")

            lib.tonewire_clap_note_off(multi, 0, 60)
            lib.tonewire_effect_process(multi, left, right, left.size)
            assertTrue(left.all { abs(it) < 1e-6f }, "it kept sounding after the note off")

            assertEquals(MidiEvent.NOTE_ON, MidiEvent.typeOf(MidiEvent.noteOn(0, 60, 100)))
        } finally {
            lib.tonewire_effect_destroy(multi)
        }
    }
}
