package io.github.nikunjsingh93.tailremote

import android.content.ContentValues
import android.content.Context
import android.os.Build
import android.os.Environment
import android.os.Handler
import android.os.HandlerThread
import android.provider.MediaStore
import android.util.Log
import android.webkit.MimeTypeMap
import java.io.File
import java.io.IOException

/**
 * The host puts files sent by a viewer into this app's private folder. This moves them to the phone's
 * Downloads, or before Android 10 to Android/data/<this app>/files/Download.
 */
class Received(private val context: Context) {
    private val thread = HandlerThread("tr-files").apply { start() }
    private val handler = Handler(thread.looper)
    private val folders = listOf("Downloads", "Desktop").map { File(context.filesDir, it) }

    private val again = object : Runnable {
        override fun run() {
            collect(false)
            handler.postDelayed(this, 2000)
        }
    }

    fun watched(on: Boolean) {
        handler.removeCallbacks(again)
        if (on) handler.post(again) else handler.post { collect(true) }
    }

    fun close() { thread.quitSafely() }

    private fun collect(tidy: Boolean) {
        for (root in folders) {
            // A file gets its real name only once it is complete.
            root.walkBottomUp().filter { it.isFile && !it.name.startsWith(".") }.forEach { f ->
                try {
                    move(f, f.parentFile!!.toRelativeString(root))
                } catch (e: Exception) {
                    Log.e("TailRemote", "Could not move a received file to Downloads", e)
                }
            }
            // Folders may still be in use while somebody is connected. delete() leaves full ones alone.
            if (tidy) root.walkBottomUp().filter { it.isDirectory && it != root }.forEach { it.delete() }
        }
    }

    private fun move(file: File, folder: String) {
        if (Build.VERSION.SDK_INT < 29) {
            val to = File(context.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS) ?: return, folder)
            to.mkdirs()
            var free = File(to, file.name)
            var n = 2
            while (free.exists()) free = File(to, "${file.nameWithoutExtension} (${n++}).${file.extension}".trimEnd('.'))
            file.copyTo(free)
            file.delete()
            return
        }
        val resolver = context.contentResolver
        val type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(file.extension.lowercase())
        val row = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, file.name)
            put(MediaStore.MediaColumns.MIME_TYPE, type ?: "application/octet-stream")
            put(MediaStore.MediaColumns.RELATIVE_PATH, "Download/$folder".trimEnd('/'))
            put(MediaStore.MediaColumns.IS_PENDING, 1)
        }) ?: throw IOException("no entry")
        try {
            resolver.openOutputStream(row)!!.use { o -> file.inputStream().use { it.copyTo(o, 256 * 1024) } }
            resolver.update(row, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
        } catch (e: Exception) {
            resolver.delete(row, null, null)
            throw e
        }
        file.delete()
    }
}
