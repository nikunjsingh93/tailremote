package io.github.nikunjsingh93.tailremote

import android.content.Context
import android.os.Build
import android.provider.Settings.Global
import java.security.SecureRandom

const val PORT = 7444
private const val CODE_CHARS = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"

/** What the app remembers: the phone's name, the access code and whether to start by itself. */
class Settings(context: Context) {
    private val prefs = context.applicationContext.getSharedPreferences("host", Context.MODE_PRIVATE)
    private val deviceName = Global.getString(context.contentResolver, Global.DEVICE_NAME)

    var name: String
        get() = prefs.getString("name", null) ?: deviceName ?: Build.MODEL ?: "Android"
        set(v) = prefs.edit().putString("name", v.trim().take(60).ifEmpty { null }).apply()

    /** The first part of http://name.local, made the way the host makes it. */
    val address: String
        get() = name.lowercase().map { if (it in 'a'..'z' || it in '0'..'9') it else if (it in " ._-") '-' else null }
            .filterNotNull().joinToString("").replace(Regex("-+"), "-").trim('-').take(63).ifEmpty { "android" }

    val code: String
        get() = prefs.getString("code", null) ?: newCode()

    fun newCode(): String {
        val r = SecureRandom()
        val c = String(CharArray(6) { CODE_CHARS[r.nextInt(CODE_CHARS.length)] })
        prefs.edit().putString("code", c).apply()
        return c
    }

    var startOnBoot: Boolean
        get() = prefs.getBoolean("boot", false)
        set(v) = prefs.edit().putBoolean("boot", v).apply()
}
