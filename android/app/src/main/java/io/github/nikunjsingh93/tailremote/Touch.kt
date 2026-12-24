package io.github.nikunjsingh93.tailremote

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityService.GestureResultCallback
import android.accessibilityservice.GestureDescription
import android.accessibilityservice.GestureDescription.StrokeDescription
import android.graphics.Path
import android.graphics.Point
import android.os.Handler
import android.os.SystemClock
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Turns the viewer's mouse or finger into touches. Android plays short gestures; each one here
 * continues the one before, so a finger can stay down for as long as the viewer holds it.
 */
class Touch(private val service: AccessibilityService, private val handler: Handler) {
    private enum class Mode { NONE, POINTER, SCROLL, PINCH }

    private var mode = Mode.NONE
    private var pointerX = 0.5f
    private var pointerY = 0.5f

    // The fingers: where they are, where they should be, and whether they should be down.
    private var strokes: List<StrokeDescription>? = null
    private var at = listOf<Point>()
    private var target = listOf<Point>()
    private var wantDown = false
    private var busy = false

    private var scrollX = 0f
    private var scrollY = 0f
    private var lastWheel = 0L
    private var pinchScale = 1f
    private var pinchCenter = Point()

    fun move(x: Float, y: Float) = handler.post {
        pointerX = x.coerceIn(0f, 1f)
        pointerY = y.coerceIn(0f, 1f)
        if (mode == Mode.POINTER && wantDown) {
            target = listOf(pointer())
            pump()
        }
    }

    fun button(button: Int, down: Boolean) = handler.post {
        when (button) {
            0 -> if (down) press(Mode.POINTER, listOf(pointer())) else if (mode == Mode.POINTER) lift()
            1 -> if (down) global(AccessibilityService.GLOBAL_ACTION_HOME)
            2, 3 -> if (down) global(AccessibilityService.GLOBAL_ACTION_BACK)
            4 -> if (down) global(AccessibilityService.GLOBAL_ACTION_RECENTS)
        }
    }

    fun global(action: Int) { service.performGlobalAction(action) }

    fun release() = handler.post { lift() }

    fun wheel(dx: Float, dy: Float) = handler.post {
        if (mode == Mode.POINTER || mode == Mode.PINCH) return@post
        val gain = service.resources.displayMetrics.density * 0.9f
        scrollX -= dx * gain
        scrollY -= dy * gain
        lastWheel = SystemClock.uptimeMillis()
        if (mode == Mode.NONE) startScroll()
    }

    fun magnify(phase: Int, hasPos: Boolean, x: Float, y: Float, amount: Float) = handler.post {
        val (w, h) = size()
        when (phase) {
            0 -> {
                pinchCenter = Point(((if (hasPos) x else 0.5f).coerceIn(.25f, .75f) * w).roundToInt(),
                    ((if (hasPos) y else 0.5f).coerceIn(.2f, .8f) * h).roundToInt())
                pinchScale = 1f
                press(Mode.PINCH, pinchPoints())
                if (amount != 0f) pinch(amount)
            }
            1 -> if (mode == Mode.PINCH) pinch(amount)
            else -> if (mode == Mode.PINCH) lift()
        }
    }

    private fun pinch(amount: Float) {
        pinchScale = (pinchScale * (1f + amount.coerceIn(-0.9f, 4f))).coerceIn(0.25f, 4f)
        target = pinchPoints()
        pump()
    }

    private fun pinchPoints(): List<Point> {
        val (w, h) = size()
        val r = (minOf(w, h) * 0.11f * pinchScale).roundToInt().coerceAtLeast(24)
        return listOf(clamp(pinchCenter.x - r, pinchCenter.y + r), clamp(pinchCenter.x + r, pinchCenter.y - r))
    }

    private fun size(): Pair<Int, Int> = Screen.size(service)

    private fun clamp(x: Int, y: Int): Point {
        val (w, h) = size()
        return Point(x.coerceIn(0, w - 1), y.coerceIn(0, h - 1))
    }

    private fun pointer(): Point {
        val (w, h) = size()
        return clamp((pointerX * w).toInt(), (pointerY * h).toInt())
    }

    private fun press(m: Mode, points: List<Point>) {
        if (strokes != null && at.size != points.size) strokes = null // a new gesture ends the old one
        mode = m
        scrollX = 0f
        scrollY = 0f
        target = points
        wantDown = true
        pump()
    }

    private fun lift() {
        wantDown = false
        pump()
    }

    private fun startScroll() {
        val (w, h) = size()
        // Away from the edges, where a swipe would mean Back or Home.
        val p = pointer()
        press0(Point(p.x.coerceIn(w / 10, w * 9 / 10), p.y.coerceIn(h * 15 / 100, h * 85 / 100)))
    }

    private fun press0(p: Point) {
        mode = Mode.SCROLL
        target = listOf(p)
        wantDown = true
        pump()
    }

    /** One step of the scrolling finger: quick at first, then slower, and still before it lifts. */
    private fun scrollStep() {
        val (w, h) = size()
        val left = SystemClock.uptimeMillis() - lastWheel
        if (abs(scrollX) < 1f && abs(scrollY) < 1f) {
            if (left > 90) lift() else handler.postDelayed({ if (mode == Mode.SCROLL && !busy) scrollStep() }, 15)
            return
        }
        val sx = part(scrollX)
        val sy = part(scrollY)
        val x = at[0].x + sx
        val y = at[0].y + sy
        if (x !in w / 40..w * 39 / 40 || y !in h / 20..h * 19 / 20) {
            lift() // ran out of screen: the finger goes back to where it started
            return
        }
        scrollX -= sx
        scrollY -= sy
        target = listOf(Point(x, y))
        send(target, STEP_MS, true)
    }

    private fun part(rest: Float): Int {
        val s = (rest * 0.4f).roundToInt()
        return if (s == 0 && abs(rest) >= 1f) (if (rest > 0) 1 else -1) else s
    }

    /** Sends what is missing between where the fingers are and where they should be. */
    private fun pump() {
        if (busy) return
        if (strokes == null) {
            if (wantDown) send(target, 1, true) else idle()
        } else if (wantDown && mode == Mode.SCROLL) {
            scrollStep()
        } else if (at != target) {
            send(target, MOVE_MS, wantDown)
        } else if (!wantDown) {
            send(at, 1, false)
        }
    }

    private fun idle() {
        val was = mode
        mode = Mode.NONE
        if (was == Mode.SCROLL && (abs(scrollX) >= 1f || abs(scrollY) >= 1f)) startScroll()
    }

    private fun send(to: List<Point>, ms: Long, goesOn: Boolean) {
        val old = strokes
        val next = to.mapIndexed { i, p ->
            val from = if (old != null) at[i] else p
            val path = Path().apply {
                moveTo(from.x.toFloat(), from.y.toFloat())
                lineTo(p.x.toFloat(), p.y.toFloat())
            }
            if (old != null) old[i].continueStroke(path, 0, ms, goesOn) else StrokeDescription(path, 0, ms, goesOn)
        }
        val g = GestureDescription.Builder().apply { next.forEach { addStroke(it) } }.build()
        busy = true
        at = to
        strokes = if (goesOn) next else null
        if (!service.dispatchGesture(g, done, handler)) done.onCancelled(g)
    }

    private val done = object : GestureResultCallback() {
        override fun onCompleted(gesture: GestureDescription?) {
            busy = false
            pump()
        }

        /** Someone touched the phone itself, or the gesture could not go on. */
        override fun onCancelled(gesture: GestureDescription?) {
            busy = false
            strokes = null
            wantDown = false
            scrollX = 0f
            scrollY = 0f
            mode = Mode.NONE
        }
    }

    private companion object {
        const val MOVE_MS = 4L
        const val STEP_MS = 12L
    }
}
