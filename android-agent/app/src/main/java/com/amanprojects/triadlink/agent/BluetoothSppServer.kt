package com.amanprojects.triadlink.agent

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothServerSocket
import android.bluetooth.BluetoothSocket
import android.content.Context
import org.json.JSONObject
import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.util.concurrent.Executors

class BluetoothSppServer(
    private val context: Context,
    private val onCommand: (JSONObject) -> JSONObject
) {
    @Volatile
    private var running = false
    private var serverSocket: BluetoothServerSocket? = null
    private val executor = Executors.newCachedThreadPool()

    @SuppressLint("MissingPermission")
    fun start() {
        if (running) return
        val btManager = context.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        val adapter: BluetoothAdapter = btManager?.adapter ?: return
        if (!adapter.isEnabled) return

        running = true
        executor.execute {
            try {
                val ss = adapter.listenUsingRfcommWithServiceRecord(
                    "TriadLinkSPP",
                    AgentConfig.BT_SPP_UUID
                )
                serverSocket = ss
                while (running) {
                    val client = ss.accept() ?: continue
                    executor.execute { handleClient(client) }
                }
            } catch (_: SecurityException) {
                // BLUETOOTH_CONNECT runtime permission not granted yet.
            } catch (_: Throwable) {
                // Adapter disabled or socket closed.
            } finally {
                running = false
            }
        }
    }

    private fun handleClient(socket: BluetoothSocket) {
        socket.use { s ->
            try {
                val reader = BufferedReader(InputStreamReader(s.inputStream, Charsets.UTF_8))
                val writer = BufferedWriter(OutputStreamWriter(s.outputStream, Charsets.UTF_8))
                val line = reader.readLine() ?: return
                val requestJson = try {
                    JSONObject(line)
                } catch (_: Throwable) {
                    JSONObject().put("type", "shell").put("command", line)
                }
                val reply = onCommand(requestJson)
                writer.write(reply.toString())
                writer.newLine()
                writer.flush()
            } catch (_: Throwable) {
                // RFCOMM stream interrupted.
            }
        }
    }

    fun stop() {
        running = false
        try { serverSocket?.close() } catch (_: Throwable) {}
        serverSocket = null
        executor.shutdownNow()
    }
}
