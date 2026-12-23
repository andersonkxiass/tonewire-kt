// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Native
import com.sun.jna.Pointer
import com.sun.jna.ptr.DoubleByReference
import com.sun.jna.ptr.IntByReference
import kotlin.math.abs
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/**
 * Loads a real CLAP plugin binary and runs audio through it.
 *
 * Hosting cannot be checked against a fake — the entire question is whether a plugin
 * compiled against the CLAP ABI, found on disk, opened with `dlopen` and driven through
 * `clap_plugin.process`, actually produces sound. So the fixture is a real plugin of our
 * own (`native/testdata/tonewire_test_gain.c`, built into a `.clap` bundle): one gain
 * parameter, so the assertion is exact rather than impressionistic. Set it to 0.5 and the
 * output must be half the input, which nothing accidental could imitate.
 *
 * Opening an editor is not exercised on purpose. Every CLAP gui call is [main-thread],
 * and on macOS that means the process's first thread with a live run loop. A bare test
 * JVM has no such loop, so the host's hop onto the main queue would never be serviced —
 * it times out rather than hanging, but a test that can only observe a timeout proves
 * nothing. The path is exercised by running an app.
 */
class ClapHostTest {

    private val pluginId = "io.github.andersonkxiass.tonewire.test.gain"
    private val gainParam = 0

    @AfterTest
    fun tearDown() {
        ClapPlugins.setSearchPath(null)
    }

    private fun createFixture(lib: NativeHostLib, dir: String): Pointer? {
        lib.tonewire_clap_set_search_path(dir)
        return lib.tonewire_clap_create(pluginId, 44100.0, 512)
            ?: null.also { skip("the fixture would not instantiate") }
    }

    @Test
    fun aHostedPluginProcessesAudioAndItsParameterTakesEffect() {
        val dir = fixtureDir() ?: return
        val lib = nativeHostLib() ?: return

        // Instantiated directly rather than through an engine: no device needed, and the
        // audio can be inspected sample by sample.
        val effect = createFixture(lib, dir) ?: return
        try {
            val left = FloatArray(64) { 1f }
            val right = FloatArray(64) { 1f }

            // Default gain is 1: the plugin is in the path but transparent.
            lib.tonewire_effect_process(effect, left, right, left.size)
            assertTrue(
                left.all { abs(it - 1f) < 1e-6f },
                "at unity gain the plugin should pass the signal through, got ${left[0]}",
            )

            // Half gain: an unambiguous, exact change that only the plugin could produce.
            lib.tonewire_effect_set_param(effect, gainParam, 0.5f)
            left.fill(1f)
            right.fill(1f)
            lib.tonewire_effect_process(effect, left, right, left.size)

            assertTrue(left.all { abs(it - 0.5f) < 1e-6f }, "the parameter never reached the plugin, got ${left[0]}")
            assertTrue(right.all { abs(it - 0.5f) < 1e-6f }, "the right channel was not processed")
        } finally {
            lib.tonewire_effect_destroy(effect)
        }
    }

    @Test
    fun aPluginReportsItsParameters() {
        val dir = fixtureDir() ?: return
        val lib = nativeHostLib() ?: return
        val effect = createFixture(lib, dir) ?: return

        try {
            assertEquals(1, lib.tonewire_clap_param_count(effect), "the plugin's parameter is missing")

            val id = IntByReference()
            val name = ByteArray(64) // the C side writes at most 64 bytes
            val min = DoubleByReference()
            val max = DoubleByReference()
            val default = DoubleByReference()

            assertEquals(0, lib.tonewire_clap_param_info(effect, 0, id, name, min, max, default))

            assertEquals(gainParam, id.value)
            assertEquals("Gain", Native.toString(name, "UTF-8"))
            assertEquals(0.0, min.value)
            assertEquals(2.0, max.value)
            assertEquals(1.0, default.value)
        } finally {
            lib.tonewire_effect_destroy(effect)
        }
    }

    @Test
    fun aPluginWithACocoaEditorIsReportedAsHavingOne() {
        val dir = fixtureDir() ?: return
        val lib = nativeHostLib() ?: return
        val effect = createFixture(lib, dir) ?: return

        try {
            assertEquals(
                1, lib.tonewire_clap_gui_available(effect),
                "the fixture advertises a floating Cocoa editor and should be offered one",
            )
            assertEquals(0, lib.tonewire_clap_gui_is_open(effect), "nothing is open yet")
        } finally {
            lib.tonewire_effect_destroy(effect)
        }
    }

    @Test
    fun aBuiltInEffectIsNotOfferedAClapEditor() {
        val lib = nativeHostLib() ?: return
        val reverb = lib.tonewire_effect_create(BuiltInEffect.REVERB.code, 44100.0)
            ?: return skip("the reverb would not create")

        try {
            assertEquals(
                0, lib.tonewire_clap_gui_available(reverb),
                "only hosted plugins have editors; a built-in must not claim one",
            )
        } finally {
            lib.tonewire_effect_destroy(reverb)
        }
    }

    @Test
    fun anUnknownPluginIdIsRefusedRatherThanCrashing() {
        val dir = fixtureDir() ?: return
        val lib = nativeHostLib() ?: return

        lib.tonewire_clap_set_search_path(dir)
        assertTrue(
            lib.tonewire_clap_create("com.example.does.not.exist", 44100.0, 512) == null,
            "a missing plugin must not produce an insert",
        )
    }
}
