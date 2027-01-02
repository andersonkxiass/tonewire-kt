// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import kotlin.test.Test
import kotlin.test.assertEquals

/**
 * The packed format is the contract with the C engine on every platform
 * (`type(8) | channel(8) | data1(8) | data2(8)`, tonewire_engine.h), so it is pinned here,
 * in common code, where each target runs it.
 */
class MidiEventTest {

    @Test
    fun aNoteOnPacksTypeChannelKeyAndVelocity() {
        assertEquals(0x01_03_3C_64, MidiEvent.noteOn(channel = 3, key = 60, velocity = 100))
        assertEquals(MidiEvent.NOTE_ON, MidiEvent.typeOf(MidiEvent.noteOn(3, 60, 100)))
        assertEquals(3, MidiEvent.channelOf(MidiEvent.noteOn(3, 60, 100)))
    }

    @Test
    fun aBendSplitsFourteenBitsLowByteFirstAndIsClamped() {
        // 8192 at rest: low seven bits 0, high seven bits 64.
        assertEquals(0x03_00_00_40, MidiEvent.pitchBend(0, 8192))
        assertEquals(MidiEvent.pitchBend(0, 16383), MidiEvent.pitchBend(0, 99_999))
        assertEquals(MidiEvent.pitchBend(0, 0), MidiEvent.pitchBend(0, -5))
    }

    @Test
    fun aProgramChangeCarriesTheDrumBank() {
        // TONEWIRE_PROGRAM_CHANGE = 5; the GM drum bank 128 does not fit seven bits but fits eight.
        assertEquals(0x05_09_80_00, MidiEvent.programChange(channel = 9, bank = 128, program = 0))
        assertEquals(MidiEvent.PROGRAM_CHANGE, MidiEvent.typeOf(MidiEvent.programChange(2, 0, 33)))
    }

    @Test
    fun theEffectCodesMatchTheCEnum() {
        // tonewire_effects.h: REVERB=1, DELAY=2, GATE=3, OVERDRIVE=4, JAZZ_AMP=5, COMPRESSOR=6, EQ=7, CHORUS=8,
        // DEESSER=9, WIDTH=10, LIMITER=11.
        assertEquals((1..11).toList(), BuiltInEffect.entries.map { it.code })
        assertEquals(BuiltInEffect.OVERDRIVE, BuiltInEffect.of(4))
        assertEquals(null, BuiltInEffect.of(100))
    }
}
