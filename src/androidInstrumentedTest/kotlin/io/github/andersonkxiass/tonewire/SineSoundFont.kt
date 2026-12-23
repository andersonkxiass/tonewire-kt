// SPDX-License-Identifier: MIT
package io.github.andersonkxiass.tonewire

import java.io.ByteArrayOutputStream
import java.io.File
import kotlin.math.PI
import kotlin.math.roundToInt
import kotlin.math.sin

/**
 * The smallest SoundFont that plays: one preset (bank 0, program 0) whose one instrument
 * loops a 440 Hz sine. Written here so the device tests need no bank shipped with them.
 *
 * 44 kHz makes a 440 Hz cycle exactly 100 samples, so the loop is seamless.
 */
internal object SineSoundFont {

    private const val RATE = 44_000
    private const val CYCLE = 100
    private const val LENGTH = CYCLE * 10

    fun write(file: File): File {
        file.writeBytes(bytes())
        return file
    }

    private fun bytes(): ByteArray {
        val samples = ByteArrayOutputStream().apply {
            for (i in 0 until LENGTH) word((sin(2 * PI * i / CYCLE) * 16_000).roundToInt())
            repeat(46) { word(0) } // the 46 zero samples every sample must be followed by
        }.toByteArray()

        val info = list("INFO", chunk("ifil", le(2, 2) + le(1, 2)) + chunk("isng", zstr("EMU8000", 8)) + chunk("INAM", zstr("Sine", 6)))
        val sdta = list("sdta", chunk("smpl", samples))
        val pdta = list(
            "pdta",
            chunk("phdr", phdr("Sine", preset = 0, bag = 0) + phdr("EOP", preset = 0, bag = 1)) +
                chunk("pbag", le(0, 2) + le(0, 2) + le(1, 2) + le(0, 2)) +
                chunk("pmod", ByteArray(10)) +
                chunk("pgen", gen(41, 0) + gen(0, 0)) + // instrument 0
                chunk("inst", zstr("Sine", 20) + le(0, 2) + zstr("EOI", 20) + le(1, 2)) +
                chunk("ibag", le(0, 2) + le(0, 2) + le(2, 2) + le(0, 2)) +
                chunk("imod", ByteArray(10)) +
                chunk("igen", gen(54, 1) + gen(53, 0) + gen(0, 0)) + // loop continuously; sample 0 (last)
                chunk("shdr", shdr("Sine", 0, LENGTH, CYCLE, LENGTH - CYCLE, RATE, 69, 1) + shdr("EOS", 0, 0, 0, 0, 0, 0, 0)),
        )
        return riff("sfbk", info + sdta + pdta)
    }

    private fun ByteArrayOutputStream.word(v: Int) {
        write(v and 0xFF)
        write((v shr 8) and 0xFF)
    }

    private fun le(value: Long, bytes: Int) = ByteArray(bytes) { ((value shr (8 * it)) and 0xFF).toByte() }
    private fun le(value: Int, bytes: Int) = le(value.toLong(), bytes)
    private fun zstr(s: String, size: Int) = ByteArray(size).also { s.toByteArray().copyInto(it, endIndex = minOf(s.length, size - 1)) }
    private fun gen(oper: Int, amount: Int) = le(oper, 2) + le(amount, 2)

    private fun chunk(id: String, body: ByteArray): ByteArray {
        val padded = if (body.size % 2 == 1) body + 0 else body
        return id.toByteArray() + le(body.size, 4) + padded
    }

    private fun list(type: String, body: ByteArray) = chunk("LIST", type.toByteArray() + body)
    private fun riff(type: String, body: ByteArray) = chunk("RIFF", type.toByteArray() + body)

    private fun phdr(name: String, preset: Int, bag: Int) =
        zstr(name, 20) + le(preset, 2) + le(0, 2) + le(bag, 2) + le(0, 4) + le(0, 4) + le(0, 4)

    private fun shdr(name: String, start: Int, end: Int, loopStart: Int, loopEnd: Int, rate: Int, pitch: Int, type: Int) =
        zstr(name, 20) + le(start, 4) + le(end, 4) + le(loopStart, 4) + le(loopEnd, 4) + le(rate, 4) +
            byteArrayOf(pitch.toByte(), 0) + le(0, 2) + le(type, 2)
}
