// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertTrue

/**
 * Exercises the real library against the real CoreAudio of whatever Mac runs it.
 *
 * Nothing here opens an input: that would ask for microphone access (and on a build
 * machine nobody is there to answer). What is checked is the part that never needs it -
 * the device list, and that open() refuses what it should refuse with a reason.
 */
class LiveAudioTest {

    private fun available(): Boolean {
        if (!LiveAudio.isAvailable) println("[skip] no audio engine library for this platform")
        return LiveAudio.isAvailable
    }

    @Test
    fun listsDevicesWithNamesAndChannels() {
        if (!available()) return
        val devices = LiveAudio.devices()
        devices.forEach { println("[device] $it") }
        // A Mac with no audio device at all is not one a test runs on.
        assertTrue(devices.isNotEmpty(), "expected at least one audio device")
        assertTrue(devices.all { it.name.isNotBlank() }, "every device has a name")
        assertTrue(devices.all { it.inputChannels >= 0 && it.outputChannels >= 0 })
        assertTrue(devices.any { it.hasOutput }, "expected some device with an output")
        assertTrue(devices.count { it.isDefaultOutput } <= 1)
    }

    @Test
    fun generationIsReadable() {
        if (!available()) return
        val first = LiveAudio.devicesGeneration()
        assertTrue(LiveAudio.devicesGeneration() >= first)
    }

    @Test
    fun refusesAnInputThatIsOnlyAnOutput() {
        if (!available()) return
        val outputOnly = LiveAudio.devices().firstOrNull { it.hasOutput && !it.hasInput } ?: run {
            println("[skip] no output-only device here")
            return
        }
        val error = assertFailsWith<LiveAudioException> { LiveAudio.open(outputOnly, 0, outputOnly) }
        assertEquals(LiveAudioException.Stage.DEVICE, error.stage)
    }

    @Test
    fun refusesAChannelTheDeviceDoesNotHave() {
        if (!available()) return
        val input = LiveAudio.devices().firstOrNull { it.hasInput } ?: return
        val output = LiveAudio.devices().first { it.hasOutput }
        val error = assertFailsWith<LiveAudioException> { LiveAudio.open(input, input.inputChannels, output) }
        assertEquals(LiveAudioException.Stage.CHANNEL, error.stage)
    }

    @Test
    fun transportsDecodeFromFourCharCodes() {
        fun code(s: String) = s.fold(0) { acc, c -> (acc shl 8) or c.code }
        assertEquals(Transport.USB, Transport.of(code("usb ")))
        assertEquals(Transport.BUILT_IN, Transport.of(code("bltn")))
        assertEquals(Transport.AGGREGATE, Transport.of(code("grup")))
        assertEquals(Transport.UNKNOWN, Transport.of(code("????")))
        assertTrue(Transport.BLUETOOTH.isWireless)
        assertTrue(!Transport.USB.isWireless)
    }
}
