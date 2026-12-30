package com.amanprojects.triadlink.agent

import android.content.pm.PackageManager
import rikka.shizuku.Shizuku
import java.io.ByteArrayOutputStream
import java.util.concurrent.TimeUnit

data class ShellResult(
    val ok: Boolean,
    val stdout: String,
    val stderr: String,
    val exitCode: Int
)

object ShellExecutor {

    private fun isShizukuReady(): Boolean {
        return try {
            Shizuku.pingBinder() &&
                Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED
        } catch (_: Throwable) {
            false
        }
    }

    fun execute(command: String, timeoutSeconds: Long = 12L): ShellResult {
        val trimmed = command.trim()
        if (trimmed.isEmpty()) {
            return ShellResult(false, "", "Empty command", 1)
        }

        return try {
            val process = if (isShizukuReady()) {
                val method = Shizuku::class.java.getDeclaredMethod(
                    "newProcess",
                    Array<String>::class.java,
                    Array<String>::class.java,
                    String::class.java
                )
                method.isAccessible = true
                method.invoke(null, arrayOf("sh", "-c", trimmed), null, null) as Process
            } else {
                ProcessBuilder("sh", "-c", trimmed).start()
            }

            val stdoutBuf = ByteArrayOutputStream()
            val stderrBuf = ByteArrayOutputStream()

            val outThread = Thread {
                process.inputStream.use { it.copyTo(stdoutBuf) }
            }
            val errThread = Thread {
                process.errorStream.use { it.copyTo(stderrBuf) }
            }
            outThread.start()
            errThread.start()

            val finished = process.waitFor(timeoutSeconds, TimeUnit.SECONDS)
            if (!finished) {
                process.destroyForcibly()
                outThread.join(500)
                errThread.join(500)
                return ShellResult(
                    ok = false,
                    stdout = stdoutBuf.toString(Charsets.UTF_8.name()),
                    stderr = "Command timed out after ${timeoutSeconds}s",
                    exitCode = 124
                )
            }

            outThread.join(500)
            errThread.join(500)
            val exitCode = process.exitValue()
            ShellResult(
                ok = exitCode == 0,
                stdout = stdoutBuf.toString(Charsets.UTF_8.name()),
                stderr = stderrBuf.toString(Charsets.UTF_8.name()),
                exitCode = exitCode
            )
        } catch (t: Throwable) {
            ShellResult(false, "", t.message ?: t.javaClass.simpleName, 1)
        }
    }
}
