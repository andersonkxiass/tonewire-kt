// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * Audio in memory: what a [TrackPlayer] plays. It starts silent; fill it with [write].
 *
 * The samples are kept outside the Java heap, which on a phone a few minutes of stereo
 * would fill, and go in and out in pieces, so a decoder's output can be written as it
 * comes. Fill a clip before playing it. Closing one that a player holds is fine: the
 * memory goes when the player has let go too.
 *
 * @throws IllegalArgumentException for a size that is not positive or does not fit in memory.
 */
class AudioClip(val frames: Long, val channels: Int = 2) : AutoCloseable {

    private var handle: Long = 0L

    internal val pointer: Long
        get() = handle.takeIf { it != 0L } ?: throw IllegalStateException("clip is closed")

    init {
        require(frames > 0) { "a clip needs at least one frame" }
        require(channels == 1 || channels == 2) { "channels must be 1 or 2" }
        NativeTracks.checkAvailable()
        handle = NativeTracks.clipCreate(frames, channels)
        require(handle != 0L) { "$frames frames of $channels channels do not fit in memory" }
    }

    /**
     * Copies the first [count] samples of [left] and [right] in at frame [at]. Without a
     * [right], a stereo clip gets [left] on both sides; a mono clip averages the two.
     */
    fun write(at: Long, left: FloatArray, right: FloatArray? = null, count: Int = left.size) {
        require(count in 0..minOf(left.size, right?.size ?: left.size)) { "count $count exceeds the buffers" }
        require(at >= 0 && at <= frames - count) { "$count frames at $at run past the clip's $frames" }
        if (count > 0) NativeTracks.clipWrite(pointer, at, left, right, count)
    }

    /**
     * Copies up to [count] frames out from frame [at], to run through an [OfflineEffect]
     * for example. Returns how many there were: fewer than [count] at the end.
     */
    fun read(at: Long, left: FloatArray, right: FloatArray? = null, count: Int = left.size): Int {
        require(count in 0..minOf(left.size, right?.size ?: left.size)) { "count $count exceeds the buffers" }
        return if (count > 0 && at in 0 until frames) NativeTracks.clipRead(pointer, at, left, right, count) else 0
    }

    override fun close() {
        val h = handle
        if (h == 0L) return
        handle = 0L
        NativeTracks.clipRelease(h)
    }
}

/**
 * Recordings as an engine's sound source: one [AudioClip] per track, all on one transport.
 * Make a [PlaybackEngine] with it, and track 0 is strip 0, with that strip's inserts,
 * fader and meter: a voice can play through an [EffectChain] on one strip, over a backing
 * track on another.
 *
 * ```
 * val player = TrackPlayer(sampleRate = 48_000.0)
 * player.setTrack(0, clip)
 * val engine = PlaybackEngine.create(player).also { it.start() }
 * engine.setInsert(0, 0, chain)
 * player.play()
 * ```
 *
 * The transport is the player's; the engine has to be running for it to move, and effects
 * ring on after it stops. Changes take effect at the next block and do not click.
 * Nothing resamples: make the player at the clips' rate, and the output device converts.
 *
 * May be used from any thread. Closing it and its engine is fine in either order.
 */
class TrackPlayer(val sampleRate: Double, val tracks: Int = 1) : AutoCloseable {

    private var handle: Long = 0L

    internal val pointer: Long
        get() = handle.takeIf { it != 0L } ?: throw IllegalStateException("player is closed")

    init {
        require(tracks in 1..MAX_TRACKS) { "tracks must be 1..$MAX_TRACKS" }
        require(sampleRate > 0) { "sampleRate must be positive" }
        NativeTracks.checkAvailable()
        handle = NativeTracks.playerCreate(tracks, sampleRate)
        if (handle == 0L) throw PlaybackException("the player could not be created")
    }

    /** Puts [clip] on [track], or empties it with null. Do it while paused: a swap is not faded. */
    fun setTrack(track: Int, clip: AudioClip?) {
        require(track in 0 until tracks) { "track must be 0..${tracks - 1}" }
        NativeTracks.playerSetClip(pointer, track, clip?.pointer ?: 0L)
    }

    /** From the [position], or from the beginning when it had reached the end. */
    fun play() = NativeTracks.playerPlay(pointer)

    /** Stops where it is; [play] goes on from there. */
    fun pause() = NativeTracks.playerPause(pointer)

    /** False once the end is reached. */
    val isPlaying: Boolean get() = NativeTracks.playerIsPlaying(pointer)

    /** Moves to [frame], playing or not. Clamped to 0..[length]. */
    fun seek(frame: Long) = NativeTracks.playerSeek(pointer, frame)

    /**
     * The next frame to be rendered. What is heard is behind it by the engine's
     * [PlaybackEngine.latencyMillis].
     */
    val position: Long get() = NativeTracks.playerPosition(pointer)

    /** The longest clip's, in frames. */
    val length: Long get() = NativeTracks.playerLength(pointer)

    /**
     * Repeats [start] until [end] (not included). From before [end], playback runs into the
     * loop and stays; from after it, it plays on to the end. A loop has to last 5 ms.
     */
    fun setLoop(start: Long, end: Long) {
        require(start in 0 until end) { "a loop needs 0 <= start < end, not $start, $end" }
        require(NativeTracks.playerSetLoop(pointer, start, end)) { "a loop of ${end - start} frames is too short" }
    }

    /** Plays on past the loop's end. */
    fun clearLoop() {
        NativeTracks.playerSetLoop(pointer, 0, 0)
    }

    override fun close() {
        val h = handle
        if (h == 0L) return
        handle = 0L
        NativeTracks.playerRelease(h)
    }

    companion object {
        const val MAX_TRACKS = 32
    }
}

/** `native/tonewire_tracks.h`, each platform's way. Handles are native pointers as Long. */
internal expect object NativeTracks {
    /** @throws PlaybackException when the native library did not load. */
    fun checkAvailable()

    fun clipCreate(frames: Long, channels: Int): Long
    fun clipRelease(clip: Long)
    fun clipWrite(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int
    fun clipRead(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int

    fun playerCreate(tracks: Int, sampleRate: Double): Long
    fun playerRelease(player: Long)
    fun playerSetClip(player: Long, track: Int, clip: Long)
    fun playerPlay(player: Long)
    fun playerPause(player: Long)
    fun playerSeek(player: Long, frame: Long)
    fun playerSetLoop(player: Long, start: Long, end: Long): Boolean
    fun playerPosition(player: Long): Long
    fun playerIsPlaying(player: Long): Boolean
    fun playerLength(player: Long): Long
}
