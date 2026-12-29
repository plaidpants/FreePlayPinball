package org.vpinball.app

import android.graphics.Bitmap
import android.graphics.ImageDecoder
import android.graphics.Rect
import android.util.Size
import java.io.File
import java.io.InputStream
import java.util.zip.ZipInputStream

/** A file chosen by the user as the backglass of a table: a picture, a .directb2s, or a .zip with one of them. */
object BackglassFile {
    private const val MAX_WIDTH = 2048
    private val pictures = setOf("jpg", "jpeg", "png", "webp", "bmp")

    /**
     * Copies what is usable from [input] to [picture] or [b2s], only one of them being written.
     *
     * @throws Exception with a message for the user when there is nothing usable
     */
    fun read(input: InputStream, picture: File, b2s: File, work: File) {
        work.outputStream().use { input.copyTo(it) }
        val head = ByteArray(4096)
        val length = work.inputStream().use { it.read(head) }.coerceAtLeast(0)
        val isZip = length > 4 && head[0] == 'P'.code.toByte() && head[1] == 'K'.code.toByte()
        if (isZip) extract(work, File(work.path + ".entry"))
        if (isB2S(work)) {
            if (!work.renameTo(b2s)) work.copyTo(b2s, overwrite = true)
            return
        }
        val bitmap =
            try {
                decode(work)
            } catch (e: Exception) {
                throw Exception("This file is neither a picture nor a .directb2s file.")
            }
        picture.outputStream().use { bitmap.compress(Bitmap.CompressFormat.JPEG, 92, it) }
    }

    /** Replaces the .zip by the .directb2s it has, otherwise by its largest picture. */
    private fun extract(zip: File, entryFile: File) {
        var found = false
        var bestSize = 0L
        try {
            for (wantB2S in listOf(true, false)) {
                ZipInputStream(zip.inputStream().buffered()).use { stream ->
                    while (!(wantB2S && found)) {
                        val entry = stream.nextEntry ?: break
                        val extension = entry.name.substringAfterLast('.', "").lowercase()
                        if (entry.isDirectory || !(if (wantB2S) extension == "directb2s" else extension in pictures)) continue
                        val candidate = File(entryFile.path + ".new")
                        candidate.outputStream().use { stream.copyTo(it) }
                        if (candidate.length() > bestSize) {
                            bestSize = candidate.length()
                            candidate.copyTo(entryFile, overwrite = true)
                        }
                        candidate.delete()
                        found = true
                    }
                }
                if (found) break
            }
            if (!found) throw Exception("There is no picture nor .directb2s file in this .zip file.")
            entryFile.copyTo(zip, overwrite = true)
        } finally {
            entryFile.delete()
        }
    }

    private fun isB2S(file: File): Boolean {
        val head = ByteArray(4096)
        val length = file.inputStream().use { it.read(head) }.coerceAtLeast(0)
        // Without the zeros of UTF-16
        return String(head, 0, length, Charsets.ISO_8859_1).replace("\u0000", "").contains("<DirectB2SData", ignoreCase = true)
    }

    /** Reduced to what can be seen on a headset, and cropped if it is not wide enough for a backglass, or too wide. */
    private fun decode(file: File): Bitmap =
        ImageDecoder.decodeBitmap(ImageDecoder.createSource(file)) { decoder, info, _ ->
            val scale = minOf(1f, MAX_WIDTH.toFloat() / info.size.width, MAX_WIDTH.toFloat() / info.size.height)
            val size = Size((info.size.width * scale).toInt().coerceAtLeast(1), (info.size.height * scale).toInt().coerceAtLeast(1))
            decoder.setTargetSize(size.width, size.height)
            val width = minOf(size.width, size.height * 2)
            val height = minOf(size.height, size.width)
            val left = (size.width - width) / 2
            val top = (size.height - height) / 2
            decoder.crop = Rect(left, top, left + width, top + height)
            decoder.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
        }
}
