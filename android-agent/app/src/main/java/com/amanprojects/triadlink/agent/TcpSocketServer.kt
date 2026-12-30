package com.amanprojects.triadlink.agent

import org.json.JSONObject
import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.Executors

class TcpSocketServer(
    private val port: Int,
    private val onCommand: (JSONObject) -> JSONObject
) {
    @Volatile
    private var running = false
    private var serverSocket: ServerSocket? = null
    private val executor = Executors.newCachedThreadPool()

    fun start() {
        if (running) return
        running = true
        executor.execute {
            try {
                val ss = ServerSocket(port)
                ss.reuseAddress = true
                serverSocket = ss
                while (running) {
                    val client = ss.accept()
                    executor.execute { handleClient(client) }
                }
            } catch (_: Throwable) {
                // Socket closed on stop or port temporarily unavailable.
            } finally {
                running = false
            }
        }
    }

    private fun handleClient(socket: Socket) {
        socket.use { s ->
            try {
                s.soTimeout = 10_000
                val reader = BufferedReader(InputStreamReader(s.getInputStream(), Charsets.UTF_8))
                val writer = BufferedWriter(OutputStreamWriter(s.getOutputStream(), Charsets.UTF_8))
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
                // Client disconnected abruptly.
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
