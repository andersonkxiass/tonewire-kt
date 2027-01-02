// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * The JNI side of `native/tonewire_jni.c`. Handles are native pointers as Long.
 *
 * The object is internal; its functions are left public on purpose, because Kotlin
 * mangles the JVM names of internal functions and JNI finds them by name.
 */
internal object TonewireJni {

    /** Whether libtonewire.so loaded. */
    val loaded: Boolean = try {
        System.loadLibrary("tonewire")
        true
    } catch (_: UnsatisfiedLinkError) {
        false
    }

    external fun fluidliteCreate(rate: Double, polyphony: Int): Long
    external fun fluidliteDestroy(synth: Long)
    external fun fluidliteLoad(synth: Long, path: String, bank: Int, program: Int): Int
    external fun fluidliteSetGain(synth: Long, gain: Float)
    external fun fluidliteSetReverb(synth: Long, size: Double, damping: Double, width: Double, level: Double)
    external fun fluidliteSetChorus(synth: Long, on: Boolean)
    external fun fluidliteActiveVoices(synth: Long): Int
    external fun fluidliteDropped(synth: Long): Int

    external fun effectCreate(type: Int, rate: Double): Long
    external fun effectCreateChain(types: IntArray, paramIndices: IntArray, paramValues: FloatArray, rate: Double): Long
    external fun effectDestroy(effect: Long)
    external fun effectSetParam(effect: Long, param: Int, value: Float)
    external fun effectProcess(effect: Long, left: FloatArray, right: FloatArray, frames: Int)
    external fun effectReset(effect: Long)
    external fun effectLatency(effect: Long): Int

    external fun clipCreate(frames: Long, channels: Int): Long
    external fun clipRelease(clip: Long)
    external fun clipWrite(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int
    external fun clipRead(clip: Long, at: Long, left: FloatArray, right: FloatArray?, count: Int): Int

    external fun tracksCreate(tracks: Int, rate: Double): Long
    external fun tracksRelease(player: Long)
    external fun tracksCreateEngine(player: Long, capacity: Int): Long
    external fun tracksSetClip(player: Long, track: Int, clip: Long): Int
    external fun tracksPlay(player: Long)
    external fun tracksPause(player: Long)
    external fun tracksSeek(player: Long, frame: Long)
    external fun tracksSetLoop(player: Long, start: Long, end: Long): Int
    external fun tracksPosition(player: Long): Long
    external fun tracksIsPlaying(player: Long): Boolean
    external fun tracksLength(player: Long): Long

    external fun engineCreateFluidLite(synth: Long, channels: Int, capacity: Int, rate: Double): Long
    external fun engineDestroy(engine: Long)
    external fun engineStart(engine: Long): Int
    external fun engineStop(engine: Long)
    external fun engineStripCount(engine: Long): Int
    external fun engineInsertSlots(): Int
    external fun engineSchedule(engine: Long, times: LongArray, messages: IntArray, count: Int): Int
    external fun engineSend(engine: Long, messages: IntArray, count: Int): Int
    external fun engineClearEvents(engine: Long)
    external fun engineSamplePosition(engine: Long): Long
    external fun engineLateEvents(engine: Long): Long
    external fun engineSetGain(engine: Long, strip: Int, value: Float)
    external fun engineSetPan(engine: Long, strip: Int, value: Float)
    external fun engineSetMuted(engine: Long, strip: Int, value: Boolean)
    external fun engineSetSoloed(engine: Long, strip: Int, value: Boolean)
    external fun engineSetMasterGain(engine: Long, value: Float)
    external fun engineMasterGain(engine: Long): Float
    external fun enginePeak(engine: Long, strip: Int): Float
    external fun engineMasterPeak(engine: Long): Float
    external fun engineClearMeters(engine: Long)
    external fun engineLatencyMs(engine: Long): Double
    external fun engineXruns(engine: Long): Int
    external fun engineSetInsert(engine: Long, chain: Int, slot: Int, type: Int): Int
    external fun engineSetInsertChain(engine: Long, chain: Int, slot: Int, types: IntArray, paramIndices: IntArray, paramValues: FloatArray): Int
    external fun engineSetInsertParam(engine: Long, chain: Int, slot: Int, param: Int, value: Float): Int
    external fun engineAllNotesOff(engine: Long, chain: Int): Int
}
