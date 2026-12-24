package io.github.nikunjsingh93.tailremote

import android.accessibilityservice.AccessibilityService
import android.content.Context
import android.media.AudioManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.SystemClock
import android.view.KeyEvent
import android.view.accessibility.AccessibilityNodeInfo
import android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction

/** Types into whatever text field has the cursor, and runs the phone's own buttons. */
class Keys(private val service: AccessibilityService, private val handler: Handler, private val copied: Copied) {

    fun text(s: String) = handler.post { insert(s) }

    fun key(code: String, down: Boolean, mods: Int) = handler.post {
        if (down) press(code, mods) else if (code.startsWith("Meta") && metaAlone) {
            service.performGlobalAction(AccessibilityService.GLOBAL_ACTION_HOME)
        }
        metaAlone = down && code.startsWith("Meta")
    }

    private var metaAlone = false

    private fun press(code: String, mods: Int) {
        BUTTONS[code]?.let { service.performGlobalAction(it); return }
        when (code) {
            "AudioVolumeUp" -> return volume(AudioManager.ADJUST_RAISE)
            "AudioVolumeDown" -> return volume(AudioManager.ADJUST_LOWER)
            "AudioVolumeMute" -> return volume(AudioManager.ADJUST_TOGGLE_MUTE)
        }
        val command = mods and (CTRL or META) != 0
        if (command) return shortcut(code)
        if (mods and ALT == 0) {
            typed(code, mods and SHIFT != 0)?.let { return insert(it.toString()) }
        }
        KEYS[code]?.let { special(it, mods) }
    }

    private fun volume(how: Int) {
        (service.getSystemService(Context.AUDIO_SERVICE) as AudioManager)
            .adjustSuggestedStreamVolume(how, AudioManager.USE_DEFAULT_STREAM_TYPE, AudioManager.FLAG_SHOW_UI)
    }

    /** Android 13 and later: the same connection a keyboard app has. */
    private fun connection() =
        if (Build.VERSION.SDK_INT >= 33) service.inputMethod?.currentInputConnection else null

    private fun focused(): AccessibilityNodeInfo? =
        service.findFocus(AccessibilityNodeInfo.FOCUS_INPUT)?.takeIf { it.isEditable }

    private fun insert(s: String) {
        if (Build.VERSION.SDK_INT >= 33) {
            connection()?.let { it.commitText(s, 1, null); return }
        }
        edit { text, from, to -> Edited(text.substring(0, from) + s + text.substring(to), from + s.length) }
    }

    private class Edited(val text: String, val cursor: Int)

    /** Older Androids: read the field, change the text, write it back. */
    private fun edit(change: (String, Int, Int) -> Edited?) {
        val node = focused() ?: return
        val text = if (node.isShowingHintText) "" else node.text?.toString() ?: ""
        val a = node.textSelectionStart.let { if (it in 0..text.length) it else text.length }
        val b = node.textSelectionEnd.let { if (it in 0..text.length) it else text.length }
        val e = change(text, minOf(a, b), maxOf(a, b)) ?: return
        node.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, Bundle().apply {
            putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, e.text)
        })
        select(node, e.cursor, e.cursor)
    }

    private fun select(node: AccessibilityNodeInfo, from: Int, to: Int) {
        node.performAction(AccessibilityNodeInfo.ACTION_SET_SELECTION, Bundle().apply {
            putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, from)
            putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, to)
        })
    }

    private fun special(key: Int, mods: Int) {
        if (Build.VERSION.SDK_INT >= 33) {
            connection()?.let {
                val now = SystemClock.uptimeMillis()
                val meta = (if (mods and SHIFT != 0) KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON else 0) or
                    (if (mods and ALT != 0) KeyEvent.META_ALT_ON or KeyEvent.META_ALT_LEFT_ON else 0) or
                    (if (mods and CTRL != 0) KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON else 0)
                it.sendKeyEvent(KeyEvent(now, now, KeyEvent.ACTION_DOWN, key, 0, meta))
                it.sendKeyEvent(KeyEvent(now, now, KeyEvent.ACTION_UP, key, 0, meta))
                return
            }
        }
        when (key) {
            KeyEvent.KEYCODE_DEL -> edit { t, a, b ->
                val from = if (a == b && a > 0) t.offsetByCodePoints(a, -1) else a
                if (from == b) null else Edited(t.removeRange(from, b), from)
            }
            KeyEvent.KEYCODE_FORWARD_DEL -> edit { t, a, b ->
                val to = if (a == b && b < t.length) t.offsetByCodePoints(b, 1) else b
                if (a == to) null else Edited(t.removeRange(a, to), a)
            }
            KeyEvent.KEYCODE_ENTER -> focused()?.let {
                if (it.isMultiLine) insert("\n")
                else if (Build.VERSION.SDK_INT >= 30) it.performAction(AccessibilityAction.ACTION_IME_ENTER.id)
            }
            KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_MOVE_HOME,
            KeyEvent.KEYCODE_MOVE_END -> focused()?.let {
                val len = it.text?.length ?: 0
                val pos = when (key) {
                    KeyEvent.KEYCODE_DPAD_LEFT -> it.textSelectionStart - 1
                    KeyEvent.KEYCODE_DPAD_RIGHT -> it.textSelectionEnd + 1
                    KeyEvent.KEYCODE_MOVE_HOME -> 0
                    else -> len
                }.coerceIn(0, len)
                select(it, pos, pos)
            }
        }
    }

    private fun shortcut(code: String) {
        val menu = MENU[code]
        if (menu != null && Build.VERSION.SDK_INT >= 33 && connection()?.performContextMenuAction(menu) != null) {
            if (code == "KeyC" || code == "KeyX") copied.soon()
            return
        }
        val node = focused()
        when (code) {
            "KeyA" -> if (node != null) select(node, 0, node.text?.length ?: 0)
            "KeyC" -> {
                (node ?: selected(service.rootInActiveWindow))?.performAction(AccessibilityNodeInfo.ACTION_COPY)
                copied.soon()
            }
            "KeyX" -> {
                node?.performAction(AccessibilityNodeInfo.ACTION_CUT)
                copied.soon()
            }
            "KeyV" -> node?.performAction(AccessibilityNodeInfo.ACTION_PASTE)
            else -> KEYS[code]?.let { special(it, CTRL) }
        }
    }

    /** Text that is marked somewhere it cannot be edited, such as in a message. */
    private fun selected(root: AccessibilityNodeInfo?): AccessibilityNodeInfo? {
        val rest = ArrayDeque(listOfNotNull(root))
        var seen = 0
        while (rest.isNotEmpty() && seen++ < 1500) {
            val n = rest.removeFirst()
            if (n.textSelectionStart >= 0 && n.textSelectionStart != n.textSelectionEnd &&
                AccessibilityAction.ACTION_COPY in n.actionList) return n
            for (i in 0 until n.childCount) n.getChild(i)?.let { rest.add(it) }
        }
        return null
    }

    private companion object {
        const val SHIFT = 1
        const val CTRL = 2
        const val ALT = 4
        const val META = 8

        val MENU = mapOf("KeyA" to android.R.id.selectAll, "KeyC" to android.R.id.copy,
            "KeyX" to android.R.id.cut, "KeyV" to android.R.id.paste)

        val BUTTONS = buildMap {
            put("Escape", AccessibilityService.GLOBAL_ACTION_BACK)
            put("AndroidBack", AccessibilityService.GLOBAL_ACTION_BACK)
            put("BrowserBack", AccessibilityService.GLOBAL_ACTION_BACK)
            put("AndroidHome", AccessibilityService.GLOBAL_ACTION_HOME)
            put("BrowserHome", AccessibilityService.GLOBAL_ACTION_HOME)
            put("AndroidRecents", AccessibilityService.GLOBAL_ACTION_RECENTS)
            put("AndroidNotifications", AccessibilityService.GLOBAL_ACTION_NOTIFICATIONS)
            put("AndroidPower", AccessibilityService.GLOBAL_ACTION_POWER_DIALOG)
        }

        val KEYS = mapOf(
            "Backspace" to KeyEvent.KEYCODE_DEL, "Delete" to KeyEvent.KEYCODE_FORWARD_DEL,
            "Enter" to KeyEvent.KEYCODE_ENTER, "NumpadEnter" to KeyEvent.KEYCODE_ENTER,
            "Tab" to KeyEvent.KEYCODE_TAB, "ArrowLeft" to KeyEvent.KEYCODE_DPAD_LEFT,
            "ArrowRight" to KeyEvent.KEYCODE_DPAD_RIGHT, "ArrowUp" to KeyEvent.KEYCODE_DPAD_UP,
            "ArrowDown" to KeyEvent.KEYCODE_DPAD_DOWN, "Home" to KeyEvent.KEYCODE_MOVE_HOME,
            "End" to KeyEvent.KEYCODE_MOVE_END, "PageUp" to KeyEvent.KEYCODE_PAGE_UP,
            "PageDown" to KeyEvent.KEYCODE_PAGE_DOWN,
        )

        const val PLAIN = "`1234567890-=[]\\;',./"
        const val SHIFTED = "~!@#$%^&*()_+{}|:\"<>?"
        val SIGNS = listOf("Backquote", "Digit1", "Digit2", "Digit3", "Digit4", "Digit5", "Digit6", "Digit7",
            "Digit8", "Digit9", "Digit0", "Minus", "Equal", "BracketLeft", "BracketRight", "Backslash",
            "Semicolon", "Quote", "Comma", "Period", "Slash")
        val PAD = mapOf("NumpadAdd" to '+', "NumpadSubtract" to '-', "NumpadMultiply" to '*',
            "NumpadDivide" to '/', "NumpadDecimal" to '.')

        /** The character a key gives on a US keyboard. */
        fun typed(code: String, shift: Boolean): Char? {
            if (code == "Space") return ' '
            if (code.length == 4 && code.startsWith("Key")) return if (shift) code[3] else code[3].lowercaseChar()
            if (code.length == 7 && code.startsWith("Numpad") && code[6].isDigit()) return code[6]
            val i = SIGNS.indexOf(code)
            if (i >= 0) return if (shift) SHIFTED[i] else PLAIN[i]
            return PAD[code]
        }
    }
}
