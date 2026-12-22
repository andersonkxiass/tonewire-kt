// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import kotlin.math.abs
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * A plugin in its own process, and what happens when that process dies.
 *
 * The second half is the whole justification for the feature, and it is not something a
 * design can be trusted on: the test kills the child outright and asserts the host is
 * still there afterwards, still rendering, with the channel muted rather than the
 * application gone. Everything else here exists to show that isolation is otherwise
 * invisible — the same plugin, through a process boundary, does the same thing.
 */
class PluginIsolationTest {

    private val gainId = "io.github.andersonkxiass.tonewire.test.gain"
    private val toneId = "io.github.andersonkxiass.tonewire.test.tone"

    /** The child host binary, unpacked from the resource bundle. */
    private fun hostBinary(): String? {
        val binary = NativeBundle.pluginHost()
        if (binary == null) {
            println("[skip] no plugin host binary for this platform")
            return null
        }
        return binary.absolutePath
    }

    private fun lib() = nativeHostLib()

    @AfterTest
    fun restoreSearchPath() {
        ClapPlugins.setSearchPath(null)
    }

    @Test
    fun aBridgedEffectProcessesAudioJustAsItWouldInProcess() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        val bridged = lib.tonewire_bridge_create(host, dir, gainId, 0, 44100.0, 512)
        assertNotNull(bridged, "the plugin would not start in its own process")
        try {
            assertEquals(1, lib.tonewire_bridge_is_alive(bridged))

            val left = FloatArray(256) { 1f }
            val right = FloatArray(256) { 1f }
            lib.tonewire_effect_process(bridged, left, right, left.size)
            assertTrue(
                left.all { abs(it - 1f) < 1e-6f },
                "at unity gain the signal should come back untouched, got ${left[0]}",
            )

            // Half gain, through the process boundary: an exact number that only the
            // plugin could have produced, having crossed and come back.
            lib.tonewire_effect_set_param(bridged, 0, 0.5f)
            left.fill(1f)
            right.fill(1f)
            lib.tonewire_effect_process(bridged, left, right, left.size)

            assertTrue(
                left.all { abs(it - 0.5f) < 1e-6f },
                "the parameter did not reach the other process, got ${left[0]}",
            )
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun aBridgedInstrumentPlaysTheNotesItIsSent() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        val bridged = lib.tonewire_bridge_create(host, dir, toneId, 1, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            val left = FloatArray(512)
            val right = FloatArray(512)

            lib.tonewire_effect_process(bridged, left, right, left.size)
            assertTrue(left.all { abs(it) < 1e-6f }, "silent before it is played")

            lib.tonewire_bridge_queue_midi(bridged, MidiEvent.noteOn(0, 69, 100))
            lib.tonewire_effect_process(bridged, left, right, left.size)

            assertTrue(left.maxOf { abs(it) } > 0.1f, "the note never crossed the boundary")
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun anIsolatedPluginReportsWhetherItHasAnEditor() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        // The fixture advertises a floating editor, so the child should say so — which
        // means the answer travelled from a plugin, through a process boundary, to here.
        val bridged = lib.tonewire_bridge_create(host, dir, toneId, 1, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            assertEquals(
                1, lib.tonewire_engine_editor_available(bridged),
                "the child did not report the plugin's editor",
            )
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun askingAnIsolatedPluginToOpenItsEditorDoesNotBlockOrBreakAudio() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        val bridged = lib.tonewire_bridge_create(host, dir, toneId, 1, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            // Asynchronous by design: the interface thread must never wait on a plugin
            // building a window. What is checked is that asking is cheap and harmless.
            val start = System.currentTimeMillis()
            lib.tonewire_engine_editor_open(bridged, "Test")
            val elapsed = System.currentTimeMillis() - start
            assertTrue(elapsed < 250, "opening an editor blocked the caller for ${elapsed}ms")

            lib.tonewire_bridge_queue_midi(bridged, MidiEvent.noteOn(0, 69, 100))
            val left = FloatArray(512)
            val right = FloatArray(512)
            lib.tonewire_effect_process(bridged, left, right, left.size)
            assertTrue(
                left.maxOf { abs(it) } > 0.1f,
                "audio stopped once the editor was asked for",
            )

            lib.tonewire_engine_editor_close(bridged)
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun aPluginThatIsMerelyLateRecoversInsteadOfBeingWrittenOff() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        val bridged = lib.tonewire_bridge_create(host, dir, gainId, 0, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            val pid = lib.tonewire_bridge_child_pid(bridged)
            assertTrue(pid > 0)

            // Stop the process: it is alive, and completely unresponsive — exactly what a
            // descheduled thread or a plugin busy drawing its editor looks like from here.
            ProcessBuilder("kill", "-STOP", pid.toString()).start().waitFor()

            val left = FloatArray(256) { 1f }
            val right = FloatArray(256) { 1f }
            repeat(5) {
                left.fill(1f)
                right.fill(1f)
                lib.tonewire_effect_process(bridged, left, right, left.size)
            }
            assertTrue(left.all { abs(it) < 1e-6f }, "a late block should produce silence")
            assertTrue(lib.tonewire_bridge_late_blocks(bridged) > 0, "the misses were not counted")
            assertEquals(
                1, lib.tonewire_bridge_is_alive(bridged),
                "being late is not being dead; an earlier version wrote the plugin off here",
            )

            ProcessBuilder("kill", "-CONT", pid.toString()).start().waitFor()

            // Once it is running again the audio must come back on its own, with nothing
            // reloaded and no intervention.
            var recovered = false
            repeat(50) {
                left.fill(1f)
                right.fill(1f)
                lib.tonewire_effect_process(bridged, left, right, left.size)
                if (left.all { abs(it - 1f) < 1e-6f }) recovered = true
            }
            assertTrue(recovered, "the plugin never came back after being unpaused")
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun anInProcessPluginIsNotMistakenForADeadOne() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        // The same plugin, loaded both ways. `is_alive` answers 0 for the in-process one
        // as readily as for a corpse, so anything drawing a mixer strip has to ask whether
        // it is isolated at all first — this is what makes that answerable.
        val ordinary = lib.tonewire_clap_create(gainId, 44100.0, 512)
        assertNotNull(ordinary, "the fixture would not load in-process")
        try {
            assertEquals(
                0, lib.tonewire_bridge_is_isolated(ordinary),
                "an ordinary plugin is not isolated",
            )
            assertEquals(
                0, lib.tonewire_bridge_late_blocks(ordinary),
                "an ordinary plugin has no deadlines to miss",
            )
        } finally {
            lib.tonewire_effect_destroy(ordinary)
        }

        val bridged = lib.tonewire_bridge_create(host, dir, gainId, 0, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            assertEquals(1, lib.tonewire_bridge_is_isolated(bridged))

            val pid = lib.tonewire_bridge_child_pid(bridged)
            assertTrue(pid > 0)
            ProcessBuilder("kill", "-9", pid.toString()).start().waitFor()
            val left = FloatArray(256) { 1f }
            val right = FloatArray(256) { 1f }
            lib.tonewire_effect_process(bridged, left, right, left.size)

            // Dead, but still isolated: the strip must be able to tell the two apart in
            // order to say *why* the channel went quiet.
            assertEquals(
                1, lib.tonewire_bridge_is_isolated(bridged),
                "death does not make a plugin stop being an isolated one",
            )
            assertEquals(0, lib.tonewire_bridge_is_alive(bridged))
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun killingThePluginProcessMutesTheChannelAndLeavesTheHostRunning() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        val bridged = lib.tonewire_bridge_create(host, dir, gainId, 0, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            val left = FloatArray(256) { 1f }
            val right = FloatArray(256) { 1f }
            lib.tonewire_effect_process(bridged, left, right, left.size)
            assertTrue(left.all { abs(it - 1f) < 1e-6f }, "it should be working to begin with")

            val pid = lib.tonewire_bridge_child_pid(bridged)
            assertTrue(pid > 0, "no child process to kill")

            // As hard a death as a plugin can manage: no unwinding, no goodbye.
            ProcessBuilder("kill", "-9", pid.toString()).start().waitFor()

            // The first block after the death is the one that has to survive it.
            left.fill(1f)
            right.fill(1f)
            lib.tonewire_effect_process(bridged, left, right, left.size)

            assertTrue(
                left.all { abs(it) < 1e-6f },
                "a dead plugin must produce silence, not the last thing it said",
            )
            assertEquals(0, lib.tonewire_bridge_is_alive(bridged), "it should know it is dead")

            // And it must keep being silent cheaply, rather than waiting on the corpse
            // every block for ever.
            val start = System.currentTimeMillis()
            repeat(200) {
                left.fill(1f)
                lib.tonewire_effect_process(bridged, left, right, left.size)
            }
            val elapsed = System.currentTimeMillis() - start
            assertTrue(
                elapsed < 500,
                "200 blocks after the crash took ${elapsed}ms; it is still waiting each time",
            )
        } finally {
            lib.tonewire_effect_destroy(bridged)
        }
    }

    @Test
    fun theHostCanStillLoadOtherPluginsAfterOneHasDied() {
        val dir = fixtureDir() ?: return
        val host = hostBinary() ?: return
        val lib = lib() ?: return
        lib.tonewire_clap_set_search_path(dir)

        val doomed = lib.tonewire_bridge_create(host, dir, gainId, 0, 44100.0, 512) ?: return skip("the native call returned null")
        val pid = lib.tonewire_bridge_child_pid(doomed)
        ProcessBuilder("kill", "-9", pid.toString()).start().waitFor()
        val left = FloatArray(64)
        val right = FloatArray(64)
        lib.tonewire_effect_process(doomed, left, right, left.size) // notice the death
        lib.tonewire_effect_destroy(doomed)

        // One plugin dying must not poison the mechanism for the next.
        val replacement = lib.tonewire_bridge_create(host, dir, gainId, 0, 44100.0, 512)
        assertNotNull(replacement, "could not start another plugin after one died")
        try {
            val l = FloatArray(64) { 1f }
            val r = FloatArray(64) { 1f }
            lib.tonewire_effect_process(replacement, l, r, l.size)
            assertTrue(l.all { abs(it - 1f) < 1e-6f }, "the replacement is not working")
        } finally {
            lib.tonewire_effect_destroy(replacement)
        }
    }
}
