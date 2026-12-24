package io.github.nikunjsingh93.tailremote

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ComponentName
import android.content.Intent
import android.graphics.Typeface
import android.media.projection.MediaProjectionConfig
import android.media.projection.MediaProjectionManager
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast
import java.net.Inet4Address
import java.net.NetworkInterface
import android.provider.Settings as SystemSettings

/** The app's only screen: how to connect, and the two things Android wants its owner to allow. */
class MainActivity : Activity() {
    private lateinit var settings: Settings
    private lateinit var status: TextView
    private lateinit var links: TextView
    private lateinit var code: TextView
    private lateinit var share: Button
    private lateinit var stop: Button
    private lateinit var control: Button
    private lateinit var controlText: TextView

    override fun onCreate(saved: Bundle?) {
        super.onCreate(saved)
        settings = Settings(this)
        setContentView(build())
        if (saved == null) handle(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handle(intent)
    }

    private fun handle(intent: Intent) {
        if (intent.action == ACTION_ASK && HostService.state != HostService.State.SHARING) ask()
    }

    override fun onResume() {
        super.onResume()
        HostService.onChange = ::refresh
        refresh()
    }

    override fun onPause() {
        HostService.onChange = null
        super.onPause()
    }

    private fun build(): View {
        val pad = dp(24)
        val column = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        fun add(v: View, top: Int) = column.addView(v, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT)
            .apply { topMargin = dp(top) })

        add(text(26f, bold = true).apply { text = getString(R.string.app_name) }, 8)
        status = text(16f)
        add(status, 4)
        share = Button(this).apply { setOnClickListener { toggle() } }
        add(share, 16)
        stop = small("Stop") { HostService.stop(this) }
        column.addView(stop)

        add(heading("Open on the other device"), 28)
        links = text(17f).apply { setTextIsSelectable(true) }
        add(links, 4)

        add(heading("Access code"), 24)
        code = text(28f, bold = true).apply {
            typeface = Typeface.MONOSPACE
            letterSpacing = 0.12f
            setOnClickListener { copy() }
        }
        add(code, 4)
        add(LinearLayout(this).apply {
            addView(small("Copy") { copy() })
            addView(small("New code") { newCode() })
        }, 4)

        add(heading("Touch and typing"), 24)
        controlText = text(15f)
        add(controlText, 4)
        control = small("Open Accessibility settings") {
            startActivity(Intent(SystemSettings.ACTION_ACCESSIBILITY_SETTINGS))
        }
        column.addView(control)

        add(heading("Options"), 24)
        add(LinearLayout(this).apply { addView(small("Change name") { rename() }) }, 0)
        @Suppress("UseSwitchCompatOrMaterialCode")
        add(Switch(this).apply {
            text = "Start when the phone turns on"
            textSize = 16f
            isChecked = settings.startOnBoot
            setOnCheckedChangeListener { _, on -> settings.startOnBoot = on }
        }, 8)
        add(text(14f).apply {
            alpha = 0.7f
            text = "Works on your own network, or over a VPN such as Tailscale. Do not open port $PORT to the " +
                "internet. Android asks for permission each time screen sharing starts."
        }, 24)

        return ScrollView(this).apply {
            addView(column)
            clipToPadding = false
            setPadding(pad, pad, pad, pad)
            setOnApplyWindowInsetsListener { v, i ->
                @Suppress("DEPRECATION")
                v.setPadding(pad + i.systemWindowInsetLeft, pad + i.systemWindowInsetTop,
                    pad + i.systemWindowInsetRight, pad + i.systemWindowInsetBottom)
                i
            }
        }
    }

    private fun refresh() {
        val s = HostService.state
        status.text = when (s) {
            HostService.State.OFF -> "Off. Nobody can connect."
            HostService.State.STARTING -> "Starting..."
            HostService.State.WAITING -> "Running, but the screen is not shared."
            HostService.State.SHARING -> "Ready to connect."
            HostService.State.FAILED -> "Could not start. Is another app using port $PORT?"
        }
        share.text = when (s) {
            HostService.State.OFF, HostService.State.FAILED -> "Start"
            HostService.State.SHARING, HostService.State.STARTING -> "Stop"
            HostService.State.WAITING -> "Share the screen"
        }
        stop.visibility = if (s == HostService.State.WAITING) View.VISIBLE else View.GONE
        links.text = (listOf("${settings.address}.local") + addresses()).joinToString("\n") { "http://$it:$PORT" }
        code.text = settings.code
        val ready = ControlService.instance != null
        controlText.text = when {
            ready -> "On. You can control this phone from the browser."
            // Android sometimes loses the service when the app is updated, but still shows it as on.
            allowed() -> "Not connected yet. If this stays, turn TailRemote off and on again under Accessibility."
            else -> "Off. The browser can only watch. To allow control, turn on TailRemote under " +
                "Accessibility (on Samsung: Installed apps)."
        }
        control.visibility = if (ready) View.GONE else View.VISIBLE
    }

    private fun allowed() = SystemSettings.Secure
        .getString(contentResolver, SystemSettings.Secure.ENABLED_ACCESSIBILITY_SERVICES).orEmpty()
        .split(':').any { ComponentName.unflattenFromString(it)?.packageName == packageName }

    private fun toggle() {
        when (HostService.state) {
            HostService.State.SHARING, HostService.State.STARTING -> HostService.stop(this)
            else -> {
                if (Build.VERSION.SDK_INT >= 33) {
                    requestPermissions(arrayOf(android.Manifest.permission.POST_NOTIFICATIONS), 2)
                } else {
                    ask()
                }
            }
        }
    }

    /** With or without the notification, go on. */
    override fun onRequestPermissionsResult(request: Int, permissions: Array<out String>, results: IntArray) {
        if (request == 2) ask()
    }

    @Suppress("DEPRECATION")
    private fun ask() {
        HostService.start(this)
        val m = getSystemService(MediaProjectionManager::class.java)
        val i = if (Build.VERSION.SDK_INT >= 34) {
            m.createScreenCaptureIntent(MediaProjectionConfig.createConfigForDefaultDisplay()) // not a single app
        } else {
            m.createScreenCaptureIntent()
        }
        startActivityForResult(i, 1)
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(request: Int, result: Int, data: Intent?) {
        if (request != 1) return
        if (result == RESULT_OK && data != null) HostService.share(this, result, data)
        if (intent.action == ACTION_ASK) {
            intent.action = null
            finish()
        }
    }

    private fun copy() {
        getSystemService(ClipboardManager::class.java).setPrimaryClip(ClipData.newPlainText("Access code", settings.code))
        Toast.makeText(this, "Copied", Toast.LENGTH_SHORT).show()
    }

    private fun newCode() = AlertDialog.Builder(this)
        .setMessage("Devices using the old code will have to enter the new one.")
        .setPositiveButton("New code") { _, _ ->
            settings.newCode()
            restarted()
        }
        .setNegativeButton("Cancel", null).show()

    private fun rename() {
        val box = EditText(this).apply {
            setText(settings.name)
            setSingleLine()
        }
        val frame = FrameLayout(this).apply {
            setPadding(dp(20), dp(8), dp(20), 0)
            addView(box)
        }
        AlertDialog.Builder(this).setTitle("Name of this phone").setView(frame)
            .setPositiveButton("Save") { _, _ ->
                settings.name = box.text.toString()
                restarted()
            }
            .setNegativeButton("Cancel", null).show()
    }

    /** The host reads its name and code when it starts. */
    private fun restarted() {
        if (HostService.state != HostService.State.OFF) {
            HostService.stop(this)
            Toast.makeText(this, "Press Start again to use the change", Toast.LENGTH_LONG).show()
        }
        refresh()
    }

    private fun addresses(): List<String> = try {
        NetworkInterface.getNetworkInterfaces().toList()
            .filter { it.isUp && !it.isLoopback && !it.name.startsWith("rmnet") && !it.name.startsWith("ccmni") }
            .sortedBy { !it.name.startsWith("wlan") }
            .flatMap { it.inetAddresses.toList() }.filterIsInstance<Inet4Address>().mapNotNull { it.hostAddress }
    } catch (e: java.net.SocketException) {
        emptyList()
    }

    private fun dp(v: Int) = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v.toFloat(), resources.displayMetrics).toInt()

    private fun text(size: Float, bold: Boolean = false) = TextView(this).apply {
        textSize = size
        val a = obtainStyledAttributes(intArrayOf(android.R.attr.textColorPrimary))
        setTextColor(a.getColorStateList(0))
        a.recycle()
        if (bold) typeface = Typeface.DEFAULT_BOLD
    }

    private fun heading(s: String) = text(14f, bold = true).apply {
        text = s
        alpha = 0.7f
    }

    private fun small(label: String, action: () -> Unit) = Button(this, null, android.R.attr.buttonBarButtonStyle).apply {
        text = label
        isAllCaps = false
        minWidth = 0
        setPadding(0, paddingTop, dp(20), paddingBottom)
        layoutParams = LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT)
        setOnClickListener { action() }
    }

    companion object { const val ACTION_ASK = "ask" }
}
