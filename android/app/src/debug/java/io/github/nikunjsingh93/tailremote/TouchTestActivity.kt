package io.github.nikunjsingh93.tailremote

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.os.Bundle
import android.util.Log
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View

/** adb shell am start -n .../.TouchTestActivity [--ez landscape true] */
class TouchTestActivity : Activity() {
    override fun onCreate(saved: Bundle?) {
        super.onCreate(saved)
        setContentView(Board(this))
        onNewIntent(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        requestedOrientation = if (intent.getBooleanExtra("landscape", false)) {
            ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        } else {
            ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        }
    }

    private class Board(context: Context) : View(context) {
        private val paint = Paint().apply { textSize = 60f; strokeWidth = 4f }
        private var scale = 1f
        private var line = "no touch yet"
        private var spots = listOf<Pair<Float, Float>>()
        private val pinch = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(d: ScaleGestureDetector): Boolean {
                scale *= d.scaleFactor
                return true
            }
        })

        override fun onTouchEvent(e: MotionEvent): Boolean {
            if (e.actionMasked == MotionEvent.ACTION_DOWN) scale = 1f
            pinch.onTouchEvent(e)
            spots = (0 until e.pointerCount).map { e.getX(it) to e.getY(it) }
            line = "${MotionEvent.actionToString(e.action)} ${e.pointerCount} finger(s) x%.2f".format(scale)
            if (e.actionMasked != MotionEvent.ACTION_MOVE) {
                Log.i("TouchTest", "$line at ${e.rawX.toInt()},${e.rawY.toInt()} held ${e.eventTime - e.downTime} ms")
            }
            invalidate()
            return true
        }

        override fun onDraw(c: Canvas) {
            // White while touched, so that a viewer can time how long a touch takes to show.
            val down = spots.isNotEmpty() && !line.startsWith("ACTION_UP")
            c.drawColor(if (down) Color.WHITE else Color.BLACK)
            paint.color = Color.GRAY
            c.drawRect(2f, 2f, width - 2f, height - 2f, Paint(paint).apply { style = Paint.Style.STROKE })
            c.drawText(line, 60f, 300f, paint)
            paint.color = Color.RED
            spots.forEach { (x, y) -> c.drawCircle(x, y, 50f, paint) }
        }
    }
}
