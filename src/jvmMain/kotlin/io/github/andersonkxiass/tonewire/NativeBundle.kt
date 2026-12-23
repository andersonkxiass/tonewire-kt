// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import java.io.File
import java.nio.file.Files

/**
 * The engine's native files - `libtonewire.dylib` and the `tonewire-plugin-host`
 * child process - unpacked from this module's resources so they can be loaded and run.
 *
 * They ship under `tonewire/<platform>/` with a `manifest.txt` naming each file:
 * jar resources cannot be listed, so the manifest is what drives extraction. The folder
 * is deliberately not `native/`, which the app that depends on this may use for its own
 * libraries - two manifests at one resource path would hide each other.
 *
 * Everything lands in one directory, so `@loader_path` references between the files
 * resolve, and it is extracted once per process.
 */
object NativeBundle {

    @Volatile private var extracted: File? = null

    /** The audio engine library, or null where none is built for this OS/arch. */
    fun engineLibrary(): File? = file(ENGINE_LIBRARY)

    /** The out-of-process plugin host, executable, or null where none is built. */
    fun pluginHost(): File? = file(PLUGIN_HOST)?.also { it.setExecutable(true) }

    /**
     * Any file of the bundle by name. Null if this platform has no bundle or the file is
     * not in its manifest; callers are expected to fall back rather than treat that as fatal.
     */
    @Synchronized
    fun file(name: String): File? {
        val dir = extracted ?: extract() ?: return null
        return File(dir, name).takeIf { it.exists() }
    }

    private fun extract(): File? {
        val platform = platformDir() ?: return null
        val loader = NativeBundle::class.java.classLoader
        val manifest = loader.getResourceAsStream("$platform/manifest.txt")
            ?.bufferedReader()?.readLines()?.map { it.trim() }?.filter { it.isNotEmpty() }
            ?: return null

        val dir = Files.createTempDirectory("tonewire").toFile().apply { deleteOnExit() }
        for (name in manifest) {
            val stream = loader.getResourceAsStream("$platform/$name") ?: run {
                println("[tonewire] bundle resource missing: $platform/$name")
                return null
            }
            val out = File(dir, name)
            stream.use { input -> out.outputStream().use { input.copyTo(it) } }
            out.setReadable(true)
            out.deleteOnExit()
        }
        extracted = dir
        return dir
    }

    /** Resource folder for the running OS/arch, or null if nothing is built for it. */
    private fun platformDir(): String? {
        val os = System.getProperty("os.name", "").lowercase()
        val arch = System.getProperty("os.arch", "").lowercase()
        val a = when {
            "aarch64" in arch || "arm64" in arch -> "aarch64"
            "x86_64" in arch || "amd64" in arch -> "x86_64"
            else -> return null
        }
        return when {
            "mac" in os || "darwin" in os -> "tonewire/macos-$a"
            else -> null
        }
    }

    const val ENGINE_LIBRARY = "libtonewire.dylib"
    const val PLUGIN_HOST = "tonewire-plugin-host"
}
