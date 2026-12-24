package io.github.nikunjsingh93.tailremote

import android.accessibilityservice.AccessibilityService
import android.os.Handler
import android.os.HandlerThread
import android.view.accessibility.AccessibilityEvent

/** Taps, swipes and types for the viewer. Android only allows that to an accessibility service. */
class ControlService : AccessibilityService() {
    private var thread: HandlerThread? = null

    override fun onServiceConnected() {
        val t = HandlerThread("tr-input").apply { start() }
        thread = t
        val handler = Handler(t.looper)
        touch = Touch(this, handler)
        keys = Keys(this, handler)
        instance = this
        Native.accessibility(true)
        HostService.running?.controlReady()
    }

    override fun onDestroy() {
        if (instance === this) {
            instance = null
            touch = null
            keys = null
            Native.accessibility(false)
        }
        thread?.quitSafely()
        super.onDestroy()
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {}
    override fun onInterrupt() {}

    companion object {
        @Volatile var instance: ControlService? = null
        @Volatile var touch: Touch? = null
        @Volatile var keys: Keys? = null
    }
}
