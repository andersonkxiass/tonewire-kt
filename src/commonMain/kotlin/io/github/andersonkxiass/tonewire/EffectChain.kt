// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

/**
 * One effect in an [EffectChain]: what it is, the [params] that differ from its defaults
 * (by index: [EqParam], [CompressorParam]...), and whether it starts [bypassed].
 */
data class EffectStep(
    val effect: BuiltInEffect,
    val params: Map<Int, Float> = emptyMap(),
    val bypassed: Boolean = false,
)

/**
 * Built-in effects run in order as one. The same chain goes in an engine insert
 * ([PlaybackEngine.setInsert]) to be heard and in an [OfflineEffect] to be exported, and
 * it is the same C in both.
 *
 * This describes the chain as it starts. To turn a knob on a running one, set a parameter
 * at the index [param] gives: `engine.setInsertParam(strip, slot, EffectChain.param(1,
 * CompressorParam.RATIO), 6f)`. To add, remove or reorder effects, set a new chain.
 *
 * @param mix 0 the unprocessed signal .. 1 the processed one. The two are lined up, so a
 * look-ahead in the chain does not comb against the dry signal.
 */
data class EffectChain(val steps: List<EffectStep>, val mix: Float = 1f) {

    init {
        require(steps.size in 1..MAX_STEPS) { "a chain takes 1..$MAX_STEPS effects, not ${steps.size}" }
        steps.forEach { step ->
            step.params.keys.forEach {
                require(it in 0 until step.effect.paramCount) { "${step.effect} has no parameter $it" }
            }
        }
    }

    constructor(vararg steps: EffectStep) : this(steps.toList())

    /** The chain as `tonewire_chain_create` takes it. */
    internal val types: IntArray get() = IntArray(steps.size) { steps[it].effect.code }

    internal val settings: List<Pair<Int, Float>>
        get() = buildList {
            add(MIX to mix)
            steps.forEachIndexed { i, step ->
                step.params.forEach { (index, value) -> add(param(i, index) to value) }
                if (step.bypassed) add(bypass(i) to 1f)
            }
        }

    companion object {
        const val MAX_STEPS = 16

        /** The index of [mix]. */
        const val MIX = 0

        /** The index of parameter [param] of the effect at [step]. */
        fun param(step: Int, param: Int): Int {
            require(step in 0 until MAX_STEPS) { "step must be 0..${MAX_STEPS - 1}" }
            require(param in 0 until BYPASS) { "param must be 0..${BYPASS - 1}" }
            return ((step + 1) shl 8) or param
        }

        /** The index that bypasses the effect at [step]: 1 bypassed, 0 heard. */
        fun bypass(step: Int): Int {
            require(step in 0 until MAX_STEPS) { "step must be 0..${MAX_STEPS - 1}" }
            return ((step + 1) shl 8) or BYPASS
        }

        private const val BYPASS = 255
    }
}
