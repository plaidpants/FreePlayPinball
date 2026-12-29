package org.vpinball.app

import android.content.Context

/**
 * ROM sets are often split: the files shared by all the versions of a machine are only in the .zip of one of them (its parent), and the other versions
 * can not run without it. The list comes from PinMAME (CORE_CLONEDEF).
 */
object RomParents {
    private lateinit var context: Context

    private val parents: Map<String, String> by lazy {
        context.resources.openRawResource(R.raw.rom_parents).bufferedReader().useLines { lines ->
            lines.map { it.split(' ') }.filter { it.size == 2 }.associate { it[0] to it[1] }
        }
    }

    fun initialize(context: Context) {
        this.context = context.applicationContext
    }

    /** The other sets which may hold files of [rom], closest first. */
    fun of(rom: String): List<String> {
        val result = mutableListOf<String>()
        var parent = parents[rom.lowercase()]
        while (parent != null && parent !in result) {
            result.add(parent)
            parent = parents[parent]
        }
        return result
    }
}
