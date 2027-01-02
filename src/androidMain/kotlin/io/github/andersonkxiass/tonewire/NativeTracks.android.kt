// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

internal actual object NativeTracks {
    actual fun checkAvailable() {
        if (!TonewireJni.loaded) throw PlaybackException("libtonewire.so did not load")
    }

    actual fun clipCreate(frames: Long, channels: Int): Long = TonewireJni.clipCreate(frames, channels)
    actual fun clipRelease(clip: Long) = TonewireJni.clipRelease(clip)
    actual fun clipWrite(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int =
        TonewireJni.clipWrite(clip, at, left, right, count)
    actual fun clipRead(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int =
        TonewireJni.clipRead(clip, at, left, right, count)

    actual fun playerCreate(tracks: Int, sampleRate: Double): Long = TonewireJni.tracksCreate(tracks, sampleRate)
    actual fun playerRelease(player: Long) = TonewireJni.tracksRelease(player)
    actual fun playerSetClip(player: Long, track: Int, clip: Long) {
        TonewireJni.tracksSetClip(player, track, clip)
    }
    actual fun playerPlay(player: Long) = TonewireJni.tracksPlay(player)
    actual fun playerPause(player: Long) = TonewireJni.tracksPause(player)
    actual fun playerSeek(player: Long, frame: Long) = TonewireJni.tracksSeek(player, frame)
    actual fun playerSetLoop(player: Long, start: Long, end: Long): Boolean =
        TonewireJni.tracksSetLoop(player, start, end) == 0
    actual fun playerPosition(player: Long): Long = TonewireJni.tracksPosition(player)
    actual fun playerIsPlaying(player: Long): Boolean = TonewireJni.tracksIsPlaying(player)
    actual fun playerLength(player: Long): Long = TonewireJni.tracksLength(player)
}
