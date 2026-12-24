package io.github.nikunjsingh93.tailremote

import android.accessibilityservice.AccessibilityService
import android.content.ClipboardManager
import android.graphics.PixelFormat
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.View
import android.view.WindowManager
import android.view.accessibility.AccessibilityEvent

/**
 * Sends text that is copied on the phone to whoever is viewing it.
 *
 * Android shows the clipboard only to the app in front, and does not tell others that it changed. So this looks
 * for signs of a copy, then takes the focus for a moment with an invisible window of one pixel.
 */
class Copied(private val service: AccessibilityService) {
    private val main = Handler(Looper.getMainLooper())
    private val clipboard = service.getSystemService(ClipboardManager::class.java)
    private val windows = service.getSystemService(WindowManager::class.java)
    private val words = listOf(android.R.string.copy, android.R.string.cut, android.R.string.copyUrl)
        .map { service.getString(it).lowercase() } + listOf("copy", "copied", "cut")
    private var window: View? = null
    private var newest = 0L
    private var since = 0L

    fun event(e: AccessibilityEvent) {
        if (HostService.running?.isWatched != true) return
        val said = (e.text + e.contentDescription).filterNotNull().joinToString(" ").trim().lowercase()
        if (said.length in 1..40 && words.any { Regex("(^|\\W)${Regex.escape(it)}($|\\W)").containsMatchIn(said) }) soon()
    }

    /** Something was probably copied just now. Slow apps get a second look. */
    fun soon() = main.post {
        if (HostService.running?.isWatched != true) return@post
        since = System.currentTimeMillis() - 1500
        main.removeCallbacksAndMessages(LOOK)
        main.postDelayed({ look(true) }, LOOK, 150)
    }

    private fun look(again: Boolean) {
        if (window != null) return
        val v = object : View(service) {
            override fun onWindowFocusChanged(has: Boolean) {
                super.onWindowFocusChanged(has)
                // Not from in here: Android still uses the window after this call, and crashes if it is gone.
                if (has) main.post { focused(this, again) }
            }
        }
        val p = WindowManager.LayoutParams(1, 1, WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL or
                WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM, PixelFormat.TRANSLUCENT)
        window = v
        try {
            windows.addView(v, p)
        } catch (e: RuntimeException) {
            Log.w("TailRemote", "Could not look at the clipboard", e)
            window = null
            return
        }
        main.postDelayed({ if (window === v) close() }, 800)
    }

    private fun focused(v: View, again: Boolean) {
        if (window !== v) return
        val found = read()
        close()
        if (!found && again) main.postDelayed({ look(false) }, LOOK, 500)
    }

    private fun close() {
        val v = window ?: return
        window = null
        try {
            windows.removeViewImmediate(v)
        } catch (e: RuntimeException) {
            Log.w("TailRemote", "The window was gone already", e)
        }
    }

    /** True when there was a new copy, also one that is not sent. */
    private fun read(): Boolean {
        val clip = try { clipboard.primaryClip } catch (e: RuntimeException) { null } ?: return false
        val time = clip.description.timestamp
        if (time < since || time == newest) return false
        newest = time
        if (clip.itemCount == 0 || clip.description.label == LABEL) return true // came from the viewer
        // Password managers mark what they copy. That stays on the phone.
        if (clip.description.extras?.getBoolean("android.content.extra.IS_SENSITIVE") == true) return other()
        if (!clip.description.hasMimeType("text/*")) return other()
        val text = (0 until clip.itemCount).mapNotNull { clip.getItemAt(it).run { text ?: uri?.toString() } }
            .joinToString("\n")
        if (text.isNotEmpty()) Native.copied(text.toByteArray())
        return true
    }

    /** Only that something was copied, so that the viewer's next paste does not replace it. */
    private fun other(): Boolean {
        Native.copied(ByteArray(0))
        return true
    }

    companion object {
        const val LABEL = "TailRemote"
        private val LOOK = Any()
    }
}
