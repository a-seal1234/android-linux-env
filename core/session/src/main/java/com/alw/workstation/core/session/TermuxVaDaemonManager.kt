package com.alw.workstation.core.session

import android.util.Log
import java.io.File
import java.util.concurrent.TimeUnit

/**
 * TASK-048: host lifecycle manager for the `termux-va` Android NDK `AMediaCodec`
 * daemon, packaged from `lfdevs/termux-va` as `nativeLibraryDir/lib_termux_va.so`
 * (same pattern as `lib_proot.so` / `lib_ld_fast.so`).
 *
 * When an `LD_FAST` + `FREEDRENO_KGSL` session starts, it launches the daemon with
 * `TERMUX_VA_SOCKET_DIR` pointing at the host socket directory inside
 * `files/fakefs/tmp/termux-va`, so the daemon binds its Unix socket at the host path
 * the guest maps to `/tmp/termux-va/termux-va.sock` (MOUNT_REWRITE). On session stop
 * and in `SessionCleanupCoordinator.closeAllSessions()` it terminates the daemon
 * cleanly (destroy → grace → destroyForcibly) and purges the socket file, so no
 * `AMediaCodec` instance or stale `termux-va.sock` survives.
 */
class TermuxVaDaemonManager(
    private val daemonBinaryPath: String,
    private val socketDir: File,
    private val processStarter: (String, Map<String, String>) -> Process = { path, env ->
        val pb = ProcessBuilder(listOf(path))
        pb.environment().putAll(env)
        pb.start()
    },
    private val gracePeriodMs: Long = 1200L,
    private val sleeper: (Long) -> Unit = { Thread.sleep(it) },
    private val socketPoller: (File, Long) -> Boolean = { file, timeoutMs ->
        val deadline = System.currentTimeMillis() + timeoutMs
        var bound = false
        while (System.currentTimeMillis() < deadline) {
            if (file.exists()) {
                bound = true
                break
            }
            Thread.sleep(50)
        }
        bound
    }
) {
    companion object {
        private const val TAG = "ALW::TermuxVaDaemon"
        const val SOCKET_NAME = "termux-va.sock"
        const val GUEST_SOCKET_PATH = "/tmp/termux-va/termux-va.sock"
        const val SOCKET_DIR_ENV = "TERMUX_VA_SOCKET_DIR"
        const val SOCKET_WAIT_TIMEOUT_MS = 3000L
    }

    private var process: Process? = null

    val socketFile: File get() = File(socketDir, SOCKET_NAME)
    val isRunning: Boolean get() = process?.isAlive == true

    /**
     * Launches the daemon (idempotent: a live daemon is not re-launched). Exports
     * `TERMUX_VA_SOCKET_DIR` = the host socket directory so the daemon binds
     * `<socketDir>/termux-va.sock`; the guest sees it as
     * `/tmp/termux-va/termux-va.sock` via MOUNT_REWRITE. Returns true when the
     * socket file is bound within [SOCKET_WAIT_TIMEOUT_MS].
     */
    fun start(): Boolean {
        val current = process
        if (current != null && current.isAlive) {
            Log.i(TAG, "termux-va daemon already running")
            return true
        }
        if (!socketDir.exists()) socketDir.mkdirs()
        val env = mutableMapOf<String, String>(SOCKET_DIR_ENV to socketDir.absolutePath)
        val proc = try {
            processStarter(daemonBinaryPath, env)
        } catch (e: Throwable) {
            Log.e(TAG, "termux-va daemon launch failed: ${e.message}")
            null
        } ?: return false
        process = proc
        Log.i(TAG, "termux-va daemon launched (socket dir=${socketDir.absolutePath})")
        val bound = socketPoller(socketFile, SOCKET_WAIT_TIMEOUT_MS)
        if (!bound) {
            Log.w(TAG, "termux-va socket ${socketFile.absolutePath} not bound after ${SOCKET_WAIT_TIMEOUT_MS}ms")
        }
        return bound
    }

    /**
     * Terminates the daemon (destroy → grace → destroyForcibly) and purges the
     * socket file. Never throws; a missing process/socket is skipped.
     */
    fun stop() {
        val proc = process ?: return
        if (proc.isAlive) {
            try {
                proc.destroy()
                val finished = proc.waitFor(gracePeriodMs, TimeUnit.MILLISECONDS)
                if (!finished && proc.isAlive) proc.destroyForcibly()
            } catch (_: Throwable) {}
        }
        try {
            if (socketFile.exists() && socketFile.delete()) {
                Log.i(TAG, "termux-va socket purged: ${socketFile.absolutePath}")
            }
        } catch (_: Throwable) {}
        process = null
    }
}