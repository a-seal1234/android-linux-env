package com.alw.workstation.core.session

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.util.concurrent.TimeUnit

/**
 * JVM test double for android.os.Process-style process handling. The manager only
 * needs isAlive()/destroy()/destroyForcibly()/waitFor(long,TimeUnit), so the double
 * controls those without spawning a real Android ELF process.
 */
class FakeProcess(private var alive: Boolean = true) : Process() {
    override fun getOutputStream(): OutputStream = ByteArrayOutputStream()
    override fun getInputStream(): InputStream = ByteArrayInputStream(ByteArray(0))
    override fun getErrorStream(): InputStream = ByteArrayInputStream(ByteArray(0))
    override fun waitFor(): Int = 0
    override fun exitValue(): Int = 0
    override fun destroy() { alive = false }
    override fun isAlive(): Boolean = alive
    override fun destroyForcibly(): Process { alive = false; return this }
    override fun waitFor(timeout: Long, unit: TimeUnit): Boolean { alive = false; return true }
}

class TermuxVaDaemonManagerTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    @Test
    fun startExportsSocketDirEnvAndLaunchesTheDaemon() {
        val socketDir = tempFolder.newFolder("termux-va")
        val capturedEnvs = mutableListOf<Map<String, String>>()
        val launchedPaths = mutableListOf<String>()
        val manager = TermuxVaDaemonManager(
            daemonBinaryPath = "/nativeLibs/lib_termux_va.so",
            socketDir = socketDir,
            processStarter = { path, env ->
                launchedPaths.add(path)
                capturedEnvs.add(env)
                FakeProcess()
            },
            socketPoller = { _, _ -> true }
        )

        val bound = manager.start()

        assertTrue("socket must be bound", bound)
        assertTrue("daemon must be running", manager.isRunning)
        assertEquals(1, launchedPaths.size)
        assertEquals("/nativeLibs/lib_termux_va.so", launchedPaths[0])
        assertEquals(1, capturedEnvs.size)
        assertEquals(
            socketDir.absolutePath,
            capturedEnvs[0][TermuxVaDaemonManager.SOCKET_DIR_ENV]
        )
    }

    @Test
    fun startIsIdempotentAndDoesNotRelaunchALiveDaemon() {
        val socketDir = tempFolder.newFolder("termux-va")
        val launches = mutableListOf<String>()
        val manager = TermuxVaDaemonManager(
            daemonBinaryPath = "/nativeLibs/lib_termux_va.so",
            socketDir = socketDir,
            processStarter = { path, _ -> launches.add(path); FakeProcess() },
            socketPoller = { _, _ -> true }
        )

        manager.start()
        val second = manager.start()

        assertTrue(second)
        assertEquals("only one launch must occur", 1, launches.size)
    }

    @Test
    fun stopTerminatesTheDaemonAndPurgesTheSocket() {
        val socketDir = tempFolder.newFolder("termux-va")
        val socket = File(socketDir, TermuxVaDaemonManager.SOCKET_NAME)
        socket.createNewFile()
        val manager = TermuxVaDaemonManager(
            daemonBinaryPath = "/nativeLibs/lib_termux_va.so",
            socketDir = socketDir,
            processStarter = { _, _ -> FakeProcess() },
            socketPoller = { _, _ -> true }
        )

        manager.start()
        assertTrue(manager.isRunning)
        manager.stop()

        assertFalse("daemon must be terminated", manager.isRunning)
        assertFalse("socket must be purged", socket.exists())
    }

    @Test
    fun stopWithNoRunningDaemonIsANoOp() {
        val socketDir = tempFolder.newFolder("termux-va-noop")
        val manager = TermuxVaDaemonManager(
            daemonBinaryPath = "/nativeLibs/lib_termux_va.so",
            socketDir = socketDir,
            processStarter = { _, _ -> FakeProcess() },
            socketPoller = { _, _ -> true }
        )

        manager.stop()

        assertFalse(manager.isRunning)
    }
}