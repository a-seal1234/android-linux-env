package com.alw.workstation.core.proot.opencl

import com.alw.workstation.core.proot.shizuku.ShizukuCommandResult
import com.alw.workstation.core.proot.shizuku.ShizukuShellRunner
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * TASK-047 OpenCL vendor pull unit tests. Verifies the Shizuku elevated-privilege
 * workflow: /vendor probe, dependency lib pull, bind-mount generation, and the
 * blocker-recording path when SELinux denies /vendor read.
 */
class OpenClVendorBinderTest {

    private class MockShizukuShellRunner(
        private val handler: (List<String>) -> ShizukuCommandResult
    ) : ShizukuShellRunner {
        val executedCommands: MutableList<List<String>> = mutableListOf()
        override fun execute(command: List<String>): ShizukuCommandResult {
            executedCommands.add(command)
            return handler(command)
        }
    }

    @Test
    fun testMockBinderProbeSucceeds() {
        val binder = MockOpenClVendorBinder(probeSucceeds = true)
        val result = binder.pullVendorLibs()

        assertTrue(result.probeSucceeded)
        assertTrue(result.isSuccess)
        assertEquals(0, result.exitCode)
        assertEquals(4, result.stagedLibs.size)
        assertEquals(4, result.bindMounts.size)
        for (mount in result.bindMounts) {
            assertTrue(mount.guestPath!!.startsWith("/opt/opencl/vendor/"))
            assertTrue(mount.isReadOnly)
        }
    }

    @Test
    fun testMockBinderProbeDenied() {
        val binder = MockOpenClVendorBinder(probeSucceeds = false)
        val result = binder.pullVendorLibs()

        assertFalse(result.probeSucceeded)
        assertFalse(result.isSuccess)
        assertEquals(1, result.exitCode)
        assertEquals(0, result.stagedLibs.size)
        assertEquals(0, result.bindMounts.size)
        assertEquals("SELinux denied /vendor read", result.stderr)
    }

    @Test
    fun testDefaultBinderPullWorkflow() {
        val mockRunner = MockShizukuShellRunner { cmd ->
            when {
                cmd.contains("ls") && cmd.contains("/vendor/lib64/libOpenCL.so") ->
                    ShizukuCommandResult(0, "/vendor/lib64/libOpenCL.so", "")
                cmd.contains("cp") ->
                    ShizukuCommandResult(0, "copied", "")
                else ->
                    ShizukuCommandResult(0, "", "")
            }
        }

        val binder = DefaultOpenClVendorBinder(
            shizukuShellRunner = mockRunner,
            stagingDir = java.io.File("/tmp/mock-opencl-staging")
        )

        val result = binder.pullVendorLibs()

        assertTrue(result.probeSucceeded)
        assertTrue(result.isSuccess)
        assertEquals(4, result.stagedLibs.size)
        assertEquals(4, result.bindMounts.size)
        val probeCmd = mockRunner.executedCommands.find { cmd ->
            cmd.contains("ls") && cmd.contains("/vendor/lib64/libOpenCL.so")
        }
        assertTrue(probeCmd != null)
        val cpOpenClCmd = mockRunner.executedCommands.find { cmd ->
            cmd.contains("cp") && cmd.contains("/vendor/lib64/libOpenCL.so")
        }
        assertTrue(cpOpenClCmd != null)
        val cpAdrenoCmd = mockRunner.executedCommands.find { cmd ->
            cmd.contains("cp") && cmd.contains("/vendor/lib64/libadreno.so")
        }
        assertTrue(cpAdrenoCmd != null)
        for (mount in result.bindMounts) {
            assertTrue(mount.guestPath!!.startsWith("/opt/opencl/vendor/"))
            assertTrue(mount.isReadOnly)
        }
    }

    @Test
    fun testDefaultBinderProbeDeniedRecordsBlocker() {
        val mockRunner = MockShizukuShellRunner { cmd ->
            when {
                cmd.contains("ls") && cmd.contains("/vendor/lib64/libOpenCL.so") ->
                    ShizukuCommandResult(1, "", "SELinux: /vendor/lib64/libOpenCL.so denied")
                else ->
                    ShizukuCommandResult(1, "", "cp denied")
            }
        }

        val binder = DefaultOpenClVendorBinder(
            shizukuShellRunner = mockRunner,
            stagingDir = java.io.File("/tmp/mock-opencl-staging")
        )

        val result = binder.pullVendorLibs()

        assertFalse(result.probeSucceeded)
        assertFalse(result.isSuccess)
        assertEquals(1, result.exitCode)
        assertEquals(0, result.stagedLibs.size)
        assertEquals(0, result.bindMounts.size)
        assertTrue(result.stderr.contains("SELinux"))
    }
}