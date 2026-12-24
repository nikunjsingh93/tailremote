package io.github.nikunjsingh93.tailremote

import android.app.AppOpsManager
import android.app.KeyguardManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.graphics.SurfaceTexture
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.MediaCodecList
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.util.Log
import android.view.Surface
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** Keeps the host running, and shares the screen once its owner has allowed that. */
class HostService : Service() {
    private val main = Handler(Looper.getMainLooper())
    private val worker = HandlerThread("tr-host").apply { start() }
    private val work = Handler(worker.looper)
    private lateinit var settings: Settings

    private var projection: MediaProjection? = null
    private var display: VirtualDisplay? = null
    private var texture: SurfaceTexture? = null
    private var surface: Surface? = null
    private var size = 0 to 0
    @Volatile private var watched = false
    val isWatched get() = watched
    private var endedByLock = false
    private lateinit var received: Received

    private var cpu: PowerManager.WakeLock? = null
    private var bright: PowerManager.WakeLock? = null
    private var wifi: WifiManager.WifiLock? = null
    private var multicast: WifiManager.MulticastLock? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        settings = Settings(this)
        running = this
        received = Received(this)
        foreground(false)
        takeLocks()
        getSystemService(DisplayManager::class.java).registerDisplayListener(displays, main)
        getSystemService(ConnectivityManager::class.java).registerDefaultNetworkCallback(networks)
        registerReceiver(unlocked, IntentFilter(Intent.ACTION_USER_PRESENT))
        work.post { startHost() }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> stopSelf()
            ACTION_SHARE -> {
                @Suppress("DEPRECATION")
                val data = intent.getParcelableExtra<Intent>("data")
                if (data != null) share(intent.getIntExtra("result", 0), data)
            }
            else -> controlReady()
        }
        return START_STICKY
    }

    override fun onDestroy() {
        running = null
        state = State.OFF
        getSystemService(DisplayManager::class.java).unregisterDisplayListener(displays)
        getSystemService(ConnectivityManager::class.java).unregisterNetworkCallback(networks)
        unregisterReceiver(unlocked)
        getSystemService(NotificationManager::class.java).cancel(2)
        endSharing()
        received.watched(false)
        received.close()
        work.post { Native.stop() }
        worker.quitSafely()
        listOfNotNull(cpu, bright).forEach { if (it.isHeld) it.release() }
        wifi?.let { if (it.isHeld) it.release() }
        multicast?.let { if (it.isHeld) it.release() }
        changed()
        super.onDestroy()
    }

    // ---- the host ----

    private fun startHost() {
        val web = File(filesDir, "web")
        val stamp = File(filesDir, "web.version")
        val version = packageManager.getPackageInfo(packageName, 0).lastUpdateTime.toString()
        if (!web.isDirectory || !stamp.exists() || stamp.readText() != version) {
            web.deleteRecursively()
            copyAssets("web", web)
            stamp.writeText(version)
        }
        val tablet = resources.configuration.smallestScreenWidthDp >= 600
        val ok = Native.start(filesDir.path, web.path, settings.address, if (tablet) "tablet" else "phone",
            settings.code, PORT, encoder("video/avc"), encoder("video/hevc"))
        main.post {
            if (running !== this) return@post
            state = if (ok) State.WAITING else State.FAILED
            if (projection != null && ok) state = State.SHARING
            foreground(projection != null)
            changed()
        }
    }

    private fun copyAssets(path: String, to: File) {
        val names = assets.list(path).orEmpty()
        if (names.isEmpty()) {
            to.parentFile?.mkdirs()
            assets.open(path).use { i -> to.outputStream().use { i.copyTo(it) } }
        } else {
            names.forEach { copyAssets("$path/$it", File(to, it)) }
        }
    }

    /** The phone's hardware encoder for this format, or "" when it has none. */
    private fun encoder(mime: String): String =
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { c ->
            c.isEncoder && c.supportedTypes.any { it.equals(mime, true) } && if (Build.VERSION.SDK_INT >= 29) {
                c.isHardwareAccelerated && !c.isAlias
            } else {
                !c.name.startsWith("OMX.google.") && !c.name.startsWith("c2.android.")
            }
        }.map { it.name }.firstOrNull { !it.contains("secure") && !it.contains("cq") } ?: ""

    /** From the host's threads: somebody started or stopped watching. */
    fun viewers(active: Boolean) = main.post {
        if (watched != active) received.watched(active)
        watched = active
        if (!active) Native.screenPause()
        display?.surface = if (active) surface else null
        if (active) bright?.acquire(12 * 60 * 60 * 1000L) else bright?.let { if (it.isHeld) it.release() }
        foreground(projection != null)
        changed()
    }

    /** Someone who is already watching touched the picture while the screen was off. */
    fun wake() {
        if (getSystemService(PowerManager::class.java).isInteractive) return
        main.post {
            val b = bright ?: return@post
            if (b.isHeld) b.release()
            if (watched) b.acquire(12 * 60 * 60 * 1000L)
        }
    }

    fun setClipboard(text: String): Boolean {
        // The viewer pastes as soon as this returns.
        val done = CountDownLatch(1)
        var ok = false
        main.post {
            try {
                getSystemService(ClipboardManager::class.java).setPrimaryClip(ClipData.newPlainText(Copied.LABEL, text))
                ok = true
            } catch (e: RuntimeException) {
                Log.w(TAG, "The clipboard did not take the text", e) // too long, for one
            }
            done.countDown()
        }
        return done.await(2, TimeUnit.SECONDS) && ok
    }

    // ---- sharing the screen ----

    private fun share(result: Int, data: Intent) {
        endSharing()
        foreground(true) // must come first since Android 14
        val p = try {
            getSystemService(MediaProjectionManager::class.java).getMediaProjection(result, data)
        } catch (e: RuntimeException) {
            Log.e(TAG, "Screen sharing was refused", e)
            null
        }
        if (p == null) {
            foreground(false)
            return
        }
        projection = p
        endedByLock = false
        getSystemService(NotificationManager::class.java).cancel(2)
        p.registerCallback(object : MediaProjection.Callback() {
            override fun onStop() {
                if (projection !== p) return
                endedByLock = getSystemService(KeyguardManager::class.java).isKeyguardLocked ||
                    !getSystemService(PowerManager::class.java).isInteractive
                endSharing()
                foreground(false)
            }
        }, main)

        val m = Screen.metrics(this)
        size = m.widthPixels to m.heightPixels
        val t = SurfaceTexture(false)
        t.setDefaultBufferSize(size.first, size.second)
        t.setOnFrameAvailableListener({ Native.frameAvailable() }, work)
        val s = Surface(t)
        texture = t
        surface = s
        Native.screenAttach(t, size.first, size.second, Screen.hz(this))
        display = p.createVirtualDisplay("TailRemote", size.first, size.second, m.densityDpi,
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, if (watched) s else null, null, main)
        if (state != State.FAILED) state = State.SHARING
        changed()
    }

    private fun endSharing() {
        val p = projection ?: return
        projection = null
        display?.release()
        display = null
        Native.screenDetach()
        surface?.release()
        surface = null
        texture?.release()
        texture = null
        p.stop()
        if (state == State.SHARING) state = State.WAITING
        changed()
    }

    private val displays = object : DisplayManager.DisplayListener {
        override fun onDisplayAdded(id: Int) {}
        override fun onDisplayRemoved(id: Int) {}
        override fun onDisplayChanged(id: Int) {
            val m = Screen.metrics(this@HostService)
            val now = m.widthPixels to m.heightPixels
            val d = display ?: return
            if (now == size) return
            size = now
            texture?.setDefaultBufferSize(now.first, now.second)
            Native.screenResize(now.first, now.second, Screen.hz(this@HostService))
            d.resize(now.first, now.second, m.densityDpi)
        }
    }

    /** Newer Androids end screen sharing when the phone locks. Offer it again as soon as it is unlocked. */
    private val unlocked = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (!endedByLock || projection != null) return
            endedByLock = false
            if (ControlService.instance != null && mayShareUnasked()) controlReady() else offerAgain()
        }
    }

    private fun offerAgain() {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel("again", "Share again after unlocking", NotificationManager.IMPORTANCE_HIGH))
        val ask = PendingIntent.getActivity(this, 2, Intent(this, MainActivity::class.java)
            .setAction(MainActivity.ACTION_ASK), PendingIntent.FLAG_IMMUTABLE)
        nm.notify(2, Notification.Builder(this, "again")
            .setSmallIcon(R.drawable.icon_small)
            .setContentTitle("Share the screen again?")
            .setContentText("Android stopped it when the phone was locked.")
            .setContentIntent(ask)
            .setAutoCancel(true)
            .build())
    }

    private val networks = object : ConnectivityManager.NetworkCallback() {
        override fun onLinkPropertiesChanged(network: Network, link: LinkProperties) = update()
        override fun onLost(network: Network) = update()
        private fun update() {
            work.post { Native.networkChanged() }
            changed()
        }
    }

    /**
     * With "adb shell appops set <this app> PROJECT_MEDIA allow" Android no longer asks, so a phone
     * nobody is holding can share its screen by itself. Only the control service may open the request.
     */
    fun controlReady() = main.post {
        val control = ControlService.instance ?: return@post
        if (projection != null || !mayShareUnasked()) return@post
        control.startActivity(Intent(this, MainActivity::class.java).setAction(MainActivity.ACTION_ASK)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
    }

    private fun mayShareUnasked(): Boolean = try {
        val ops = getSystemService(AppOpsManager::class.java)
        @Suppress("DEPRECATION")
        ops.checkOpNoThrow("android:project_media", applicationInfo.uid, packageName) == AppOpsManager.MODE_ALLOWED
    } catch (e: RuntimeException) {
        false
    }

    // ---- staying alive ----

    private fun takeLocks() {
        val power = getSystemService(PowerManager::class.java)
        cpu = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "TailRemote:host").apply { acquire() }
        @Suppress("DEPRECATION")
        bright = power.newWakeLock(
            PowerManager.SCREEN_BRIGHT_WAKE_LOCK or PowerManager.ACQUIRE_CAUSES_WAKEUP, "TailRemote:viewer")
            .apply { setReferenceCounted(false) }
        val w = applicationContext.getSystemService(WifiManager::class.java)
        val mode = if (Build.VERSION.SDK_INT >= 29) WifiManager.WIFI_MODE_FULL_LOW_LATENCY
            else @Suppress("DEPRECATION") WifiManager.WIFI_MODE_FULL_HIGH_PERF
        wifi = w.createWifiLock(mode, "TailRemote").apply { acquire() }
        multicast = w.createMulticastLock("TailRemote").apply { acquire() }
    }

    private fun foreground(projecting: Boolean) {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel("host", "Running", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE)
        val stop = PendingIntent.getService(this, 1, Intent(this, HostService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(this, "host")
            .setSmallIcon(R.drawable.icon_small)
            .setContentTitle(when {
                watched && projecting -> "Someone is viewing this phone"
                projecting -> "Ready to connect"
                else -> "Screen sharing is off"
            })
            .setContentText(if (projecting) "http://${settings.address}.local:$PORT" else "Tap to share the screen")
            .setContentIntent(open)
            .setOngoing(true)
            .addAction(Notification.Action.Builder(null, "Stop", stop).build())
            .build()
        when {
            Build.VERSION.SDK_INT >= 34 -> startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE or
                if (projecting) ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION else 0)
            Build.VERSION.SDK_INT >= 29 && projecting ->
                startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION)
            Build.VERSION.SDK_INT >= 29 -> startForeground(1, n, 0)
            else -> startForeground(1, n)
        }
    }

    enum class State { OFF, STARTING, WAITING, SHARING, FAILED }

    companion object {
        private const val TAG = "TailRemote"
        private const val ACTION_STOP = "stop"
        private const val ACTION_SHARE = "share"

        @Volatile var running: HostService? = null
            private set
        @Volatile var state = State.OFF
            private set
        var onChange: (() -> Unit)? = null

        private fun changed() { Handler(Looper.getMainLooper()).post { onChange?.invoke() } }

        fun start(context: Context) {
            if (state == State.OFF) state = State.STARTING
            context.startForegroundService(Intent(context, HostService::class.java))
        }

        fun share(context: Context, result: Int, data: Intent) {
            if (state == State.OFF) state = State.STARTING
            context.startForegroundService(Intent(context, HostService::class.java).setAction(ACTION_SHARE)
                .putExtra("result", result).putExtra("data", data))
        }

        fun stop(context: Context) { context.stopService(Intent(context, HostService::class.java)) }
    }
}
