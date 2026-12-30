package com.amanprojects.triadlink.agent

import android.content.Context
import android.os.Build
import android.provider.Settings
import java.util.UUID

object AgentConfig {
    private const val PREFS_NAME = "triadlink_agent_prefs"
    private const val KEY_DEVICE_ID = "device_id"
    private const val KEY_PRIMARY_URL = "primary_ws_url"
    private const val KEY_FALLBACK_URL = "fallback_ws_url"

    const val DEFAULT_PRIMARY_URL = "ws://192.168.1.100:8080/ws/agent"
    const val DEFAULT_FALLBACK_URL = "ws://127.0.0.1:8080/ws/agent"
    const val TCP_LISTEN_PORT = 9090
    val BT_SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")

    private fun prefs(context: Context) =
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    fun getDeviceId(context: Context): String {
        val stored = prefs(context).getString(KEY_DEVICE_ID, null)
        if (!stored.isNullOrBlank()) return stored

        val androidId = Settings.Secure.getString(
            context.contentResolver,
            Settings.Secure.ANDROID_ID
        )
        val generated = if (!androidId.isNullOrBlank()) {
            "${Build.MODEL.replace(" ", "_")}-${androidId.takeLast(6)}"
        } else {
            "${Build.MODEL.replace(" ", "_")}-${UUID.randomUUID().toString().take(6)}"
        }
        prefs(context).edit().putString(KEY_DEVICE_ID, generated).apply()
        return generated
    }

    fun getPrimaryUrl(context: Context): String =
        prefs(context).getString(KEY_PRIMARY_URL, DEFAULT_PRIMARY_URL) ?: DEFAULT_PRIMARY_URL

    fun getFallbackUrl(context: Context): String =
        prefs(context).getString(KEY_FALLBACK_URL, DEFAULT_FALLBACK_URL) ?: DEFAULT_FALLBACK_URL

    fun saveUrls(context: Context, primary: String, fallback: String) {
        prefs(context).edit()
            .putString(KEY_PRIMARY_URL, primary.trim().ifEmpty { DEFAULT_PRIMARY_URL })
            .putString(KEY_FALLBACK_URL, fallback.trim().ifEmpty { DEFAULT_FALLBACK_URL })
            .apply()
    }

    fun deriveStreamUrl(agentWsUrl: String, deviceId: String): String {
        val base = agentWsUrl.substringBefore("/ws/agent").trimEnd('/')
        return "$base/ws/stream/${java.net.URLEncoder.encode(deviceId, "UTF-8")}?role=producer"
    }
}
