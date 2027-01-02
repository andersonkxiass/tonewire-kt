// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import com.sun.jna.Library
import com.sun.jna.Native
import com.sun.jna.Pointer

internal actual object NativeTracks {

    private val loaded: TonewireTracksLib? by lazy {
        val file = NativeBundle.engineLibrary() ?: return@lazy null
        try {
            Native.load(file.absolutePath, TonewireTracksLib::class.java)
        } catch (e: UnsatisfiedLinkError) {
            println("[tonewire] tracks failed to load: ${e.message}")
            null
        }
    }

    private val lib: TonewireTracksLib
        get() = loaded ?: throw PlaybackException("tonewire engine library is not available on this platform")

    actual fun checkAvailable() {
        lib
    }

    private fun Pointer?.address(): Long = Pointer.nativeValue(this)

    actual fun clipCreate(frames: Long, channels: Int): Long = lib.tonewire_clip_create(frames, channels).address()
    actual fun clipRelease(clip: Long) = lib.tonewire_clip_release(Pointer(clip))
    actual fun clipWrite(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int =
        lib.tonewire_clip_write(Pointer(clip), at, left, right, count)
    actual fun clipRead(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int =
        lib.tonewire_clip_read(Pointer(clip), at, left, right, count)

    actual fun playerCreate(tracks: Int, sampleRate: Double): Long =
        lib.tonewire_tracks_create(tracks, sampleRate).address()
    actual fun playerRelease(player: Long) = lib.tonewire_tracks_release(Pointer(player))
    actual fun playerSetClip(player: Long, track: Int, clip: Long) {
        lib.tonewire_tracks_set_clip(Pointer(player), track, if (clip == 0L) null else Pointer(clip))
    }
    actual fun playerPlay(player: Long) = lib.tonewire_tracks_play(Pointer(player))
    actual fun playerPause(player: Long) = lib.tonewire_tracks_pause(Pointer(player))
    actual fun playerSeek(player: Long, frame: Long) = lib.tonewire_tracks_seek(Pointer(player), frame)
    actual fun playerSetLoop(player: Long, start: Long, end: Long): Boolean =
        lib.tonewire_tracks_set_loop(Pointer(player), start, end) == 0
    actual fun playerPosition(player: Long): Long = lib.tonewire_tracks_position(Pointer(player))
    actual fun playerIsPlaying(player: Long): Boolean = lib.tonewire_tracks_is_playing(Pointer(player)) != 0
    actual fun playerLength(player: Long): Long = lib.tonewire_tracks_length(Pointer(player))

    fun createEngine(player: Long, capacity: Int): Pointer? =
        lib.tonewire_tracks_create_engine(Pointer(player), capacity)
}

/** JNA mirror of `tonewire_tracks.h`. */
@Suppress("FunctionName")
internal interface TonewireTracksLib : Library {
    fun tonewire_clip_create(frames: Long, channels: Int): Pointer?
    fun tonewire_clip_release(clip: Pointer)
    fun tonewire_clip_write(clip: Pointer, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int
    fun tonewire_clip_read(clip: Pointer, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int

    fun tonewire_tracks_create(tracks: Int, sampleRate: Double): Pointer?
    fun tonewire_tracks_release(player: Pointer)
    fun tonewire_tracks_create_engine(player: Pointer, capacity: Int): Pointer?
    fun tonewire_tracks_set_clip(player: Pointer, track: Int, clip: Pointer?): Int
    fun tonewire_tracks_play(player: Pointer)
    fun tonewire_tracks_pause(player: Pointer)
    fun tonewire_tracks_seek(player: Pointer, frame: Long)
    fun tonewire_tracks_set_loop(player: Pointer, start: Long, end: Long): Int
    fun tonewire_tracks_position(player: Pointer): Long
    fun tonewire_tracks_is_playing(player: Pointer): Int
    fun tonewire_tracks_length(player: Pointer): Long
}
