package com.amanprojects.triadlink.agent

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.util.DisplayMetrics
import android.view.WindowManager
import androidx.core.app.NotificationCompat
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import org.json.JSONObject
import java.net.Inet4Address
import java.net.NetworkInterface
import java.util.concurrent.TimeUnit
import kotlin.math.min

class TriadAgentService : Service() {

    companion object {
        private const val CHANNEL_ID = "triadlink_persistent_channel"
        private const val NOTIF_ID = 1001

        const val ACTION_START = "com.amanprojects.triadlink.agent.START"
        const val ACTION_STOP = "com.amanprojects.triadlink.agent.STOP"
        const val ACTION_START_STREAM = "com.amanprojects.triadlink.agent.START_STREAM"
        const val ACTION_RECONNECT = "com.amanprojects.triadlink.agent.RECONNECT"
        const val EXTRA_PROJECTION_CODE = "projection_code"
        const val EXTRA_PROJECTION_DATA = "projection_data"

        @Volatile
        var isRunning: Boolean = false
            private set

        @Volatile
        var connectionState: String = "Disconnected"
            private set
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private val httpClient = OkHttpClient.Builder()
        .pingInterval(15, TimeUnit.SECONDS)
        .connectTimeout(6, TimeUnit.SECONDS)
        .readTimeout(0, TimeUnit.MILLISECONDS)
        .build()

    private var wakeLock: PowerManager.WakeLock? = null
    private var webSocket: WebSocket? = null
    private var tcpServer: TcpSocketServer? = null
    private var btServer: BluetoothSppServer? = null
    private var streamManager: ScreenStreamManager? = null

    private var activeUrl: String = ""
    private var useFallbackNext: Boolean = false
    private var backoffMs: Long = 1500L
    private var stopping: Boolean = false

    private val reconnectRunnable = Runnable { connectWebSocket() }
    private val heartbeatRunnable = object : Runnable {
        override fun run() {
            if (stopping) return
            sendHeartbeat()
            mainHandler.postDelayed(this, 15_000L)
        }
    }

    override fun onCreate() {
        super.onCreate()
        isRunning = true
        createNotificationChannel()
        startForeground(NOTIF_ID, buildNotification("Starting persistent agent…"))

        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "TriadLink::AgentWakeLock").apply {
            acquire()
        }

        streamManager = ScreenStreamManager(this, httpClient)
        tcpServer = TcpSocketServer(AgentConfig.TCP_LISTEN_PORT) { dispatchCommand(it) }.also { it.start() }
        btServer = BluetoothSppServer(this) { dispatchCommand(it) }.also { it.start() }

        connectWebSocket()
        mainHandler.postDelayed(heartbeatRunnable, 15_000L)
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopping = true
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_RECONNECT -> {
                backoffMs = 1500L
                useFallbackNext = false
                webSocket?.cancel()
                mainHandler.removeCallbacks(reconnectRunnable)
                connectWebSocket()
            }
            ACTION_START_STREAM -> {
                val code = intent.getIntExtra(EXTRA_PROJECTION_CODE, 0)
                @Suppress("DEPRECATION")
                val data = intent.getParcelableExtra<Intent>(EXTRA_PROJECTION_DATA)
                if (code != 0 && data != null) {
                    val deviceId = AgentConfig.getDeviceId(this)
                    val baseWs = activeUrl.ifEmpty { AgentConfig.getPrimaryUrl(this) }
                    val streamUrl = AgentConfig.deriveStreamUrl(baseWs, deviceId)
                    streamManager?.start(code, data, streamUrl)
                    updateNotification("Connected • Screen stream active")
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        stopping = true
        isRunning = false
        connectionState = "Stopped"
        mainHandler.removeCallbacks(reconnectRunnable)
        mainHandler.removeCallbacks(heartbeatRunnable)
        streamManager?.stop()
        tcpServer?.stop()
        btServer?.stop()
        webSocket?.close(1000, "Service stopped")
        wakeLock?.let { if (it.isHeld) it.release() }
        super.onDestroy()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    private fun connectWebSocket() {
        if (stopping) return
        val primary = AgentConfig.getPrimaryUrl(this)
        val fallback = AgentConfig.getFallbackUrl(this)
        val targetUrl = if (useFallbackNext && fallback.isNotBlank()) fallback else primary
        useFallbackNext = !useFallbackNext
        activeUrl = targetUrl

        connectionState = "Connecting ($targetUrl)"
        updateNotification("Connecting to $targetUrl…")

        val request = try {
            Request.Builder().url(targetUrl).build()
        } catch (_: Throwable) {
            scheduleReconnect()
            return
        }

        webSocket = httpClient.newWebSocket(request, object : WebSocketListener() {
            override fun onOpen(ws: WebSocket, response: Response) {
                backoffMs = 1500L
                connectionState = "Online ($targetUrl)"
                updateNotification("Online via ${detectTransport(targetUrl)}")
                ws.send(buildRegisterPayload(targetUrl).toString())
            }

            override fun onMessage(ws: WebSocket, text: String) {
                try {
                    val json = JSONObject(text)
                    val type = json.optString("type").lowercase()
                    if (type == "registered" || type == "pong") return
                    val reply = dispatchCommand(json)
                    ws.send(reply.toString())
                } catch (_: Throwable) {
                    // Malformed command ignored cleanly.
                }
            }

            override fun onClosed(ws: WebSocket, code: Int, reason: String) {
                if (!stopping) {
                    connectionState = "Reconnecting…"
                    scheduleReconnect()
                }
            }

            override fun onFailure(ws: WebSocket, t: Throwable, response: Response?) {
                if (!stopping) {
                    connectionState = "Offline (retrying in ${backoffMs / 1000}s)"
                    scheduleReconnect()
                }
            }
        })
    }

    private fun scheduleReconnect() {
        if (stopping) return
        mainHandler.removeCallbacks(reconnectRunnable)
        mainHandler.postDelayed(reconnectRunnable, backoffMs)
        backoffMs = min(backoffMs * 2L, 30_000L)
    }

    private fun buildRegisterPayload(url: String): JSONObject {
        val (w, h) = getScreenSize()
        return JSONObject()
            .put("type", "register")
            .put("deviceId", AgentConfig.getDeviceId(this))
            .put("name", "${Build.MANUFACTURER} ${Build.MODEL}")
            .put("model", Build.MODEL)
            .put("battery", getBatteryPercent())
            .put("transport", detectTransport(url))
            .put("ip", getLocalIpAddress())
            .put("screenWidth", w)
            .put("screenHeight", h)
    }

    private fun sendHeartbeat() {
        val payload = JSONObject()
            .put("type", "heartbeat")
            .put("battery", getBatteryPercent())
            .put("transport", detectTransport(activeUrl))
            .put("ip", getLocalIpAddress())
        webSocket?.send(payload.toString())
    }

    private fun dispatchCommand(json: JSONObject): JSONObject {
        val requestId = json.optString("requestId", "")
        val type = json.optString("type").lowercase()
        val action = json.optString("action").lowercase()

        if (type == "shell") {
            val cmd = json.optString("command", "")
            val res = ShellExecutor.execute(cmd)
            return JSONObject()
                .put("type", "shell_result")
                .put("requestId", requestId)
                .put("ok", res.ok)
                .put("stdout", res.stdout)
                .put("stderr", res.stderr)
                .put("exitCode", res.exitCode)
        }

        val acc = TriadAccessibilityService.instance
        val resolvedAction = if (type == "action" && action.isNotEmpty()) action else type
        val ok = when (resolvedAction) {
            "tap" -> {
                val x = json.optDouble("x", -1.0).toFloat()
                val y = json.optDouble("y", -1.0).toFloat()
                acc?.performTap(x, y) ?: ShellExecutor.execute("input tap ${x.toInt()} ${y.toInt()}").ok
            }
            "swipe" -> {
                val x1 = json.optDouble("x1", 0.0).toFloat()
                val y1 = json.optDouble("y1", 0.0).toFloat()
                val x2 = json.optDouble("x2", 0.0).toFloat()
                val y2 = json.optDouble("y2", 0.0).toFloat()
                val dur = json.optLong("duration", 250L)
                acc?.performSwipe(x1, y1, x2, y2, dur)
                    ?: ShellExecutor.execute("input swipe ${x1.toInt()} ${y1.toInt()} ${x2.toInt()} ${y2.toInt()} $dur").ok
            }
            "keyevent" -> {
                val keycode = json.optInt("keycode", json.optInt("code", -1))
                if (keycode >= 0) {
                    acc?.performKeyEvent(keycode) ?: ShellExecutor.execute("input keyevent $keycode").ok
                } else false
            }
            "text" -> {
                val txt = json.optString("text", "")
                acc?.injectText(txt) ?: ShellExecutor.execute("input text \"${txt.replace(" ", "%s")}\"").ok
            }
            else -> false
        }

        return JSONObject()
            .put("type", "action_ack")
            .put("requestId", requestId)
            .put("ok", ok)
            .put("stdout", if (ok) "ok" else "")
            .put("stderr", if (ok) "" else "Failed to execute action: $resolvedAction")
            .put("exitCode", if (ok) 0 else 1)
    }

    private fun getBatteryPercent(): Int {
        val bm = getSystemService(Context.BATTERY_SERVICE) as? BatteryManager ?: return -1
        return bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)
    }

    private fun getScreenSize(): Pair<Int, Int> {
        val metrics = DisplayMetrics()
        val wm = getSystemService(Context.WINDOW_SERVICE) as WindowManager
        @Suppress("DEPRECATION")
        wm.defaultDisplay.getRealMetrics(metrics)
        return Pair(metrics.widthPixels, metrics.heightPixels)
    }

    private fun getLocalIpAddress(): String {
        return try {
            val ifaces = NetworkInterface.getNetworkInterfaces() ?: return "unknown"
            while (ifaces.hasMoreElements()) {
                val addrs = ifaces.nextElement().inetAddresses
                while (addrs.hasMoreElements()) {
                    val addr = addrs.nextElement()
                    if (!addr.isLoopbackAddress && addr is Inet4Address) {
                        return addr.hostAddress ?: "unknown"
                    }
                }
            }
            "127.0.0.1"
        } catch (_: Throwable) {
            "unknown"
        }
    }

    private fun detectTransport(url: String): String {
        if (url.contains("127.0.0.1") || url.contains("localhost")) return "USB"
        if (url.contains("100.")) return "Internet"
        val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
        val net = cm?.activeNetwork
        val caps = cm?.getNetworkCapabilities(net)
        return when {
            caps?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true -> {
                val ip = getLocalIpAddress()
                if (ip.startsWith("192.168.43.") || ip.startsWith("192.168.137.")) "Hotspot" else "Wi-Fi"
            }
            caps?.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) == true -> "Internet"
            caps?.hasTransport(NetworkCapabilities.TRANSPORT_BLUETOOTH) == true -> "Bluetooth"
            else -> "Wi-Fi"
        }
    }

    private fun createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val channel = NotificationChannel(
                CHANNEL_ID,
                "TriadLink Core Persistence",
                NotificationManager.IMPORTANCE_LOW
            ).apply {
                description = "Keeps Triad Agent connected to TriadLink Core."
                setShowBadge(false)
            }
            val nm = getSystemService(NotificationManager::class.java)
            nm.createNotificationChannel(channel)
        }
    }

    private fun buildNotification(text: String): Notification {
        val openIntent = Intent(this, MainActivity::class.java)
        val piFlags = PendingIntent.FLAG_UPDATE_CURRENT or
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) PendingIntent.FLAG_IMMUTABLE else 0
        val pendingIntent = PendingIntent.getActivity(this, 0, openIntent, piFlags)

        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setContentTitle("Triad Agent Active")
            .setContentText(text)
            .setSmallIcon(android.R.drawable.stat_notify_sync)
            .setOngoing(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .setContentIntent(pendingIntent)
            .build()
    }

    private fun updateNotification(text: String) {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        nm.notify(NOTIF_ID, buildNotification(text))
    }
}
