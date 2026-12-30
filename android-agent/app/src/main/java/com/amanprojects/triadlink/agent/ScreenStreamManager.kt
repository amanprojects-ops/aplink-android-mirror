package com.amanprojects.triadlink.agent

import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.ImageReader
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Handler
import android.os.HandlerThread
import android.util.DisplayMetrics
import android.view.WindowManager
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okio.ByteString.Companion.toByteString
import java.io.ByteArrayOutputStream
import java.util.concurrent.TimeUnit

class ScreenStreamManager(
    private val context: Context,
    private val httpClient: OkHttpClient
) {
    private var mediaProjection: MediaProjection? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var imageReader: ImageReader? = null
    private var handlerThread: HandlerThread? = null
    private var handler: Handler? = null
    private var streamWs: WebSocket? = null
    private var lastFrameMs: Long = 0L
    private val minFrameIntervalMs = 200L // ~5 FPS lightweight stream

    @Volatile
    var isStreaming: Boolean = false
        private set

    @SuppressLint("WrongConstant")
    fun start(resultCode: Int, data: Intent, streamUrl: String) {
        stop()

        val mgr = context.getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        val projection = mgr.getMediaProjection(resultCode, data) ?: return
        mediaProjection = projection

        val metrics = DisplayMetrics()
        val wm = context.getSystemService(Context.WINDOW_SERVICE) as WindowManager
        @Suppress("DEPRECATION")
        wm.defaultDisplay.getRealMetrics(metrics)

        val width = (metrics.widthPixels / 2).coerceIn(360, 720)
        val height = (metrics.heightPixels / 2).coerceIn(640, 1280)
        val dpi = metrics.densityDpi

        val thread = HandlerThread("TriadScreenStream").apply { start() }
        handlerThread = thread
        val bgHandler = Handler(thread.looper)
        handler = bgHandler

        val request = Request.Builder().url(streamUrl).build()
        streamWs = httpClient.newWebSocket(request, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: okhttp3.Response) {
                isStreaming = true
            }

            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                isStreaming = false
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: okhttp3.Response?) {
                isStreaming = false
            }
        })

        val reader = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 2)
        imageReader = reader

        reader.setOnImageAvailableListener({ ir ->
            val now = System.currentTimeMillis()
            if (now - lastFrameMs < minFrameIntervalMs) {
                ir.acquireLatestImage()?.close()
                return@setOnImageAvailableListener
            }
            val image = ir.acquireLatestImage() ?: return@setOnImageAvailableListener
            try {
                val plane = image.planes[0]
                val buffer = plane.buffer
                val pixelStride = plane.pixelStride
                val rowStride = plane.rowStride
                val rowPadding = rowStride - pixelStride * width

                val bitmap = Bitmap.createBitmap(
                    width + rowPadding / pixelStride,
                    height,
                    Bitmap.Config.ARGB_8888
                )
                bitmap.copyPixelsFromBuffer(buffer)

                val cropped = if (rowPadding > 0) {
                    Bitmap.createBitmap(bitmap, 0, 0, width, height)
                } else {
                    bitmap
                }

                val out = ByteArrayOutputStream()
                cropped.compress(Bitmap.CompressFormat.JPEG, 55, out)
                val jpeg = out.toByteArray()

                if (cropped !== bitmap) cropped.recycle()
                bitmap.recycle()

                streamWs?.send(jpeg.toByteString(0, jpeg.size))
                lastFrameMs = now
            } catch (_: Throwable) {
                // Ignore transient frame conversion issues.
            } finally {
                image.close()
            }
        }, bgHandler)

        virtualDisplay = projection.createVirtualDisplay(
            "TriadLinkCapture",
            width,
            height,
            dpi,
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
            reader.surface,
            null,
            bgHandler
        )
        isStreaming = true
    }

    fun stop() {
        isStreaming = false
        try { virtualDisplay?.release() } catch (_: Throwable) {}
        virtualDisplay = null
        try { imageReader?.close() } catch (_: Throwable) {}
        imageReader = null
        try { streamWs?.close(1000, "Stopped") } catch (_: Throwable) {}
        streamWs = null
        try { mediaProjection?.stop() } catch (_: Throwable) {}
        mediaProjection = null
        try {
            handlerThread?.quitSafely()
            handlerThread?.join(TimeUnit.MILLISECONDS.toMillis(300))
        } catch (_: Throwable) {}
        handlerThread = null
        handler = null
    }
}
