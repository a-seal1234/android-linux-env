package com.alw.workstation.core.proot

import com.alw.workstation.core.session.model.StackProfile
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class LdFastRunnerTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    @Test
    fun buildLaunchCommand_usesStagedLinkerAndVfsPreloadWithoutNosandbox() {
        val filesDir = tempFolder.newFolder("files")
        val nativeLibDir = tempFolder.newFolder("nativeLibs")
        val dirs = RuntimeDirectories(filesDir = filesDir, nativeLibDir = nativeLibDir.absolutePath)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        val rootfsDir = dirs.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        val sessionRuntimeDir = File(dirs.fakefsBaseDir, "tmp/rt")

        val runner = LdFastRunner(
            dirs = dirs,
            kgslNodeChecker = { true }
        )

        val cmd = runner.buildLaunchCommand(profile, sessionRuntimeDir)

        assertEquals(File(nativeLibDir, "lib_ld_fast.so").absolutePath, cmd.binary)
        assertTrue(cmd.arguments.contains("--library-path"))
        assertTrue(cmd.arguments.contains("--inhibit-cache"))
        assertTrue(cmd.arguments.contains("--argv0"))
        assertEquals(rootfsDir.absolutePath, cmd.environment["ALW_LD_FAST_ROOT"])
        assertEquals(dirs.fakefsBaseDir.absolutePath, cmd.environment["ALW_LD_FAST_FAKEFS"])
        assertEquals(sessionRuntimeDir.absolutePath, cmd.environment["ALW_LD_FAST_RUNTIME"])
        assertEquals(dirs.prootLibPath, cmd.environment["ALW_PROOT_BIN"])
        assertEquals("glibc.pthread.rseq=0", cmd.environment["GLIBC_TUNABLES"])
        assertEquals("1", cmd.environment["ALW_DISABLE_NOSANDBOX"])

        val preload = cmd.environment["LD_PRELOAD"] ?: ""
        assertTrue(preload.contains("libvfs_preload.so"))
        assertFalse(preload.contains("libnosandbox.so"))
    }

    @Test
    fun stackProfile_executionBackendDefaultsToProotAndRoundTripsLdFast() {
        val defaultProfile = StackProfile.defaultArchXiaomiPad8()
        assertEquals(StackProfile.ExecutionBackend.PROOT, defaultProfile.executionBackend)

        val ldFastJson = defaultProfile.copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        ).toJson()
        val parsed = StackProfile.fromJson(ldFastJson)
        assertEquals(StackProfile.ExecutionBackend.LD_FAST, parsed.executionBackend)
    }
}
