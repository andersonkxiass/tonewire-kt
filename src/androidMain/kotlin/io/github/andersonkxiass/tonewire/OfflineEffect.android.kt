// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/** See the common declaration for what each call does. */
actual class OfflineEffect private constructor(private var handle: Long) : AutoCloseable {

    actual val latencyFrames: Int = TonewireJni.effectLatency(handle)

    actual fun setParam(index: Int, value: Float) {
        if (handle != 0L) TonewireJni.effectSetParam(handle, index, value)
    }

    actual fun process(left: FloatArray, right: FloatArray) {
        require(left.size == right.size) { "left and right differ in length" }
        process(left, right, left.size)
    }

    actual fun process(left: FloatArray, right: FloatArray, frames: Int) {
        require(frames in 0..minOf(left.size, right.size)) { "frames $frames exceeds the buffers" }
        if (handle != 0L && frames > 0) TonewireJni.effectProcess(handle, left, right, frames)
    }

    actual fun reset() {
        if (handle != 0L) TonewireJni.effectReset(handle)
    }

    actual override fun close() {
        val h = handle
        if (h == 0L) return
        handle = 0L
        TonewireJni.effectDestroy(h)
    }

    actual companion object {
        actual val isAvailable: Boolean get() = TonewireJni.loaded

        actual fun create(effect: BuiltInEffect, sampleRate: Double): OfflineEffect {
            check(TonewireJni.loaded) { "libtonewire.so did not load" }
            val handle = TonewireJni.effectCreate(effect.code, sampleRate)
            require(handle != 0L) { "could not create $effect at $sampleRate Hz" }
            return OfflineEffect(handle)
        }

        actual fun create(chain: EffectChain, sampleRate: Double): OfflineEffect {
            check(TonewireJni.loaded) { "libtonewire.so did not load" }
            val settings = chain.settings
            val handle = TonewireJni.effectCreateChain(
                chain.types,
                IntArray(settings.size) { settings[it].first },
                FloatArray(settings.size) { settings[it].second },
                sampleRate,
            )
            require(handle != 0L) { "could not create the chain at $sampleRate Hz" }
            return OfflineEffect(handle)
        }
    }
}
