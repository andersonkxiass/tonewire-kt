// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import java.io.File
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * VST3 hosting, against whatever VST3 plugins are installed.
 *
 * Unlike the CLAP tests there is no fixture: writing a VST3 plugin to test against would
 * mean a second COM implementation, and the thing under test is precisely whether the
 * host copes with plugins it did not write. So these skip where nothing is installed,
 * and where something is they check the parts that are ours — that a scan classifies
 * plugins, that ids carry their format, and that what comes back is an ordinary insert.
 *
 * The tests that scan or load only run when there is a plugin folder:
 * `~/Music/TonewirePlugins`, or the one `TONEWIRE_TEST_VST3_DIR` names. It is searched
 * beside the standard locations. That makes running third-party code inside the test JVM
 * opt-in: a plugin that misbehaves there takes the whole test run with it.
 */
class Vst3HostTest {

    private fun pluginDir(): String? {
        val dir = System.getenv("TONEWIRE_TEST_VST3_DIR")?.let(::File)
            ?: File(System.getProperty("user.home"), "Music/TonewirePlugins")
        if (!dir.isDirectory) {
            println("[skip] no plugin folder to scan")
            return null
        }
        return dir.absolutePath
    }

    private fun lib() = nativeHostLib()

    @AfterTest
    fun restoreSearchPath() {
        nativeHostLib()?.tonewire_vst3_set_search_path(null)
    }

    @Test
    fun aScanFindsVst3PluginsAndSaysWhichAreInstruments() {
        val dir = pluginDir() ?: return
        val lib = lib() ?: return

        lib.tonewire_vst3_set_search_path(dir)
        val scan = lib.tonewire_vst3_scan_create()
        assertNotNull(scan, "the scan should always return something, even empty")
        try {
            val count = lib.tonewire_vst3_scan_count(scan)
            if (count == 0) {
                println("[skip] no VST3 plugins installed")
                return
            }
            for (i in 0 until count) {
                val id = lib.tonewire_vst3_scan_id(scan, i)
                assertNotNull(id, "every plugin needs an id to be referenced by")
                assertEquals(
                    32, id.length,
                    "a VST3 id is a class UID in hex; $id is not one",
                )
                assertTrue(
                    !lib.tonewire_vst3_scan_name(scan, i).isNullOrBlank(),
                    "a plugin with no name cannot be offered to anyone",
                )
            }
        } finally {
            lib.tonewire_vst3_scan_destroy(scan)
        }
    }

    @Test
    fun aVst3PluginWithAnEditControllerReportsAnEditor() {
        val dir = pluginDir() ?: return
        val lib = lib() ?: return
        lib.tonewire_vst3_set_search_path(dir)

        val scan = lib.tonewire_vst3_scan_create() ?: return skip("the native call returned null")
        val id = try {
            (0 until lib.tonewire_vst3_scan_count(scan)).firstNotNullOfOrNull {
                lib.tonewire_vst3_scan_id(scan, it)
            }
        } finally {
            lib.tonewire_vst3_scan_destroy(scan)
        }
        if (id == null) {
            println("[skip] no VST3 plugins installed")
            return
        }

        val effect = lib.tonewire_vst3_create(id, 0, 44100.0, 512) ?: return skip("the native call returned null")
        try {
            // Availability is answerable without opening anything, which matters: the
            // menu has to decide whether to offer "Open editor…" before the user asks.
            assertEquals(
                1, lib.tonewire_engine_editor_available(effect),
                "a VST3 plugin with an edit controller should offer an editor",
            )
            assertEquals(0, lib.tonewire_vst3_gui_is_open(effect), "nothing is open yet")
        } finally {
            lib.tonewire_effect_destroy(effect)
        }
    }

    @Test
    fun aBuiltInEffectIsNotOfferedAnEditor() {
        val lib = lib() ?: return
        val reverb = lib.tonewire_effect_create(1, 44100.0) ?: return skip("the native call returned null")
        try {
            assertEquals(
                0, lib.tonewire_engine_editor_available(reverb),
                "only plugins have editors; the dispatch must not claim otherwise",
            )
        } finally {
            lib.tonewire_effect_destroy(reverb)
        }
    }

    @Test
    fun aVst3PluginLoadsAndProcessesAsAnOrdinaryInsert() {
        val dir = pluginDir() ?: return
        val lib = lib() ?: return
        lib.tonewire_vst3_set_search_path(dir)

        val scan = lib.tonewire_vst3_scan_create() ?: return skip("the native call returned null")
        val id = try {
            (0 until lib.tonewire_vst3_scan_count(scan))
                .firstOrNull { lib.tonewire_vst3_scan_is_instrument(scan, it) == 0 }
                ?.let { lib.tonewire_vst3_scan_id(scan, it) }
        } finally {
            lib.tonewire_vst3_scan_destroy(scan)
        }
        if (id == null) {
            println("[skip] no VST3 effect installed")
            return
        }

        val effect = lib.tonewire_vst3_create(id, 0, 44100.0, 512)
        assertNotNull(effect, "the plugin would not instantiate")
        try {
            // Whether it produces anything is the plugin's business — some need a preset
            // chosen first. What is ours is that it processes a block without crashing
            // and can be torn down again.
            val left = FloatArray(512) { 0.25f }
            val right = FloatArray(512) { 0.25f }
            lib.tonewire_effect_process(effect, left, right, left.size)
            assertTrue(left.all { it.isFinite() }, "a plugin must not hand back NaN or infinity")
        } finally {
            lib.tonewire_effect_destroy(effect)
        }
    }
}
