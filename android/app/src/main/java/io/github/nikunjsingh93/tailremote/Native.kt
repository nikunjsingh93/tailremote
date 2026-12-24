package io.github.nikunjsingh93.tailremote

import android.graphics.SurfaceTexture

/** The host itself (C code shared with the other platforms). The on... functions are called by it. */
object Native {
    init { System.loadLibrary("tailremote") }

    @JvmStatic external fun start(home: String, web: String, name: String, type: String, token: String,
                                  port: Int, avc: String, hevc: String): Boolean
    @JvmStatic external fun stop()
    @JvmStatic external fun networkChanged()
    @JvmStatic external fun accessibility(on: Boolean)
    @JvmStatic external fun screenAttach(texture: SurfaceTexture, width: Int, height: Int, hz: Int)
    @JvmStatic external fun screenResize(width: Int, height: Int, hz: Int)
    @JvmStatic external fun screenDetach()
    @JvmStatic external fun screenPause()
    @JvmStatic external fun frameAvailable()
    @JvmStatic external fun copied(utf8: ByteArray)

    @JvmStatic fun onMove(x: Float, y: Float) { ControlService.touch?.move(x, y) }
    @JvmStatic fun onButton(button: Int, down: Boolean) {
        if (down) HostService.running?.wake()
        ControlService.touch?.button(button, down)
    }
    @JvmStatic fun onWheel(dx: Float, dy: Float) { ControlService.touch?.wheel(dx, dy) }
    @JvmStatic fun onMagnify(phase: Int, hasPos: Boolean, x: Float, y: Float, amount: Float) {
        ControlService.touch?.magnify(phase, hasPos, x, y, amount)
    }
    @JvmStatic fun onKey(code: String, down: Boolean, mods: Int) {
        if (down) HostService.running?.wake()
        ControlService.keys?.key(code, down, mods)
    }
    @JvmStatic fun onText(utf8: ByteArray) { ControlService.keys?.text(String(utf8, Charsets.UTF_8)) }
    @JvmStatic fun onRelease() { ControlService.touch?.release() }
    @JvmStatic fun onViewers(active: Boolean) { HostService.running?.viewers(active) }
    @JvmStatic fun onClipboard(utf8: ByteArray): Boolean =
        HostService.running?.setClipboard(String(utf8, Charsets.UTF_8)) ?: false
}
