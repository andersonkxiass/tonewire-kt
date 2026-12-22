// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import kotlin.math.abs
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * A plugin standing in for the built-in synth on a channel.
 *
 * This is the capability that turns plugin hosting from "extra effects" into something
 * that changes what the sound can be, so the tests go after the thing that would
 * actually be wrong: notes not reaching the plugin, or reaching it and sounding wrong.
 *
 * The fixture is a real CLAP instrument (`tonewire_test_gain.c` builds the plugins; the
 * second is a sine at the note's own pitch), so "did the note reach it" is answerable by
 * measuring the frequency that comes out.
 */
class ClapInstrumentTest {

    private val toneId = "io.github.andersonkxiass.tonewire.test.tone"
    private val gainId = "io.github.andersonkxiass.tonewire.test.gain"

    private fun lib() = nativeHostLib()

    @AfterTest
    fun restoreSearchPath() {
        ClapPlugins.setSearchPath(null)
    }

    /** Point the host at the fixture. */
    private fun useFixture(dir: String) {
        ClapPlugins.setSearchPath(dir)
    }

    /** Count zero crossings to estimate the pitch of a rendered block. */
    private fun estimateFrequency(samples: FloatArray, sampleRate: Int): Double {
        var crossings = 0
        for (i in 1 until samples.size) {
            if (samples[i - 1] <= 0f && samples[i] > 0f) crossings++
        }
        return crossings * sampleRate.toDouble() / samples.size
    }

    @Test
    fun onlyAPluginWithNoteInputCountsAsAnInstrument() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)

        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512)
        val gain = lib.tonewire_clap_create_instrument(gainId, 44100.0, 512)
        try {
            assertNotNull(tone, "the instrument would not instantiate")
            assertEquals(1, lib.tonewire_clap_accepts_notes(tone), "the instrument takes notes")

            assertNotNull(gain, "the effect should still instantiate")
            assertEquals(
                0, lib.tonewire_clap_accepts_notes(gain),
                "an effect has no note input and must not pass as an instrument",
            )
        } finally {
            tone?.let { lib.tonewire_effect_destroy(it) }
            gain?.let { lib.tonewire_effect_destroy(it) }
        }
    }

    @Test
    fun anInstrumentIsSilentUntilItIsPlayed() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)
        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512) ?: return skip("the native call returned null")

        try {
            val left = FloatArray(512) { 1f } // deliberately dirty: it must be overwritten
            val right = FloatArray(512) { 1f }
            lib.tonewire_effect_process(tone, left, right, left.size)

            assertTrue(
                left.all { abs(it) < 1e-6f },
                "an unplayed instrument must produce silence, not whatever was in the buffer",
            )
        } finally {
            lib.tonewire_effect_destroy(tone)
        }
    }

    @Test
    fun aNoteMakesTheInstrumentSoundAtThatPitch() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)
        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512) ?: return skip("the native call returned null")

        try {
            // A4, which the fixture renders as 440 Hz — so the measurement is meaningful
            // rather than merely "something came out".
            lib.tonewire_clap_note_on(tone, 0, 69, 100)

            val left = FloatArray(4410)
            val right = FloatArray(4410)
            lib.tonewire_effect_process(tone, left, right, left.size)

            val peak = left.maxOf { abs(it) }
            assertTrue(peak > 0.1f, "the note produced nothing (peak $peak)")

            val hz = estimateFrequency(left, 44100)
            assertTrue(
                abs(hz - 440.0) < 5.0,
                "A4 should sound at about 440 Hz, measured $hz",
            )
        } finally {
            lib.tonewire_effect_destroy(tone)
        }
    }

    @Test
    fun releasingTheNoteStopsTheSound() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)
        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512) ?: return skip("the native call returned null")

        try {
            val left = FloatArray(512)
            val right = FloatArray(512)

            lib.tonewire_clap_note_on(tone, 0, 69, 100)
            lib.tonewire_effect_process(tone, left, right, left.size)
            assertTrue(left.maxOf { abs(it) } > 0.1f, "the note never sounded")

            lib.tonewire_clap_note_off(tone, 0, 69)
            lib.tonewire_effect_process(tone, left, right, left.size)

            assertTrue(
                left.all { abs(it) < 1e-6f },
                "the note kept sounding after being released",
            )
        } finally {
            lib.tonewire_effect_destroy(tone)
        }
    }

    @Test
    fun aPitchBendActuallyBendsTheInstrument() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)
        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512) ?: return skip("the native call returned null")

        try {
            lib.tonewire_clap_note_on(tone, 0, 69, 100) // A4 = 440 Hz
            val left = FloatArray(4410)
            val right = FloatArray(4410)
            lib.tonewire_effect_process(tone, left, right, left.size)
            val unbent = estimateFrequency(left, 44100)
            assertTrue(abs(unbent - 440.0) < 5.0, "expected 440 Hz to start, measured $unbent")

            // Full wheel up. The score bends against a ±12 semitone range, so this is an
            // octave — and an octave is checkable: the pitch must double.
            lib.tonewire_clap_pitch_bend(tone, 0, 16383)
            lib.tonewire_effect_process(tone, left, right, left.size)
            val bent = estimateFrequency(left, 44100)

            assertTrue(
                abs(bent - 880.0) < 15.0,
                "a full-range bend should sound an octave up at 880 Hz, measured $bent",
            )
        } finally {
            lib.tonewire_effect_destroy(tone)
        }
    }

    @Test
    fun aBendReturningToCentreLeavesTheNoteInTune() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)
        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512) ?: return skip("the native call returned null")

        try {
            lib.tonewire_clap_note_on(tone, 0, 69, 100)
            lib.tonewire_clap_pitch_bend(tone, 0, 16383)
            val left = FloatArray(4410)
            val right = FloatArray(4410)
            lib.tonewire_effect_process(tone, left, right, left.size)

            lib.tonewire_clap_pitch_bend(tone, 0, 8192) // centre
            lib.tonewire_effect_process(tone, left, right, left.size)

            val settled = estimateFrequency(left, 44100)
            assertTrue(
                abs(settled - 440.0) < 5.0,
                "releasing the bend must return to pitch, measured $settled",
            )
        } finally {
            lib.tonewire_effect_destroy(tone)
        }
    }

    @Test
    fun releasingEverythingSilencesAnInstrumentThatIgnoresChoke() {
        val dir = fixtureDir() ?: return
        val lib = lib() ?: return
        useFixture(dir)
        val tone = lib.tonewire_clap_create_instrument(toneId, 44100.0, 512) ?: return skip("the native call returned null")

        try {
            val left = FloatArray(512)
            val right = FloatArray(512)

            lib.tonewire_clap_note_on(tone, 0, 69, 100)
            lib.tonewire_effect_process(tone, left, right, left.size)
            assertTrue(left.maxOf { abs(it) } > 0.1f, "the note never sounded")

            // The fixture ignores NOTE_CHOKE, as a real plugin did — so this only works
            // if the host releases the keys it knows are held.
            lib.tonewire_clap_all_notes_off(tone, 0)
            lib.tonewire_effect_process(tone, left, right, left.size)

            assertTrue(
                left.all { abs(it) < 1e-6f },
                "stopping left the instrument ringing; a choke is not a release",
            )
        } finally {
            lib.tonewire_effect_destroy(tone)
        }
    }
}
