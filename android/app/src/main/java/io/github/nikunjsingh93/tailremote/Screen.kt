package io.github.nikunjsingh93.tailremote

import android.content.Context
import android.hardware.display.DisplayManager
import android.util.DisplayMetrics
import android.view.Display
import kotlin.math.roundToInt

/** The phone's own screen as it is held now. */
object Screen {
    fun metrics(context: Context): DisplayMetrics = DisplayMetrics().also {
        @Suppress("DEPRECATION") display(context).getRealMetrics(it)
    }

    fun size(context: Context): Pair<Int, Int> = metrics(context).let { it.widthPixels to it.heightPixels }

    fun hz(context: Context): Int =
        display(context).supportedModes.maxOf { it.refreshRate }.roundToInt().coerceAtLeast(30)

    private fun display(context: Context): Display =
        (context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager).getDisplay(Display.DEFAULT_DISPLAY)
}
