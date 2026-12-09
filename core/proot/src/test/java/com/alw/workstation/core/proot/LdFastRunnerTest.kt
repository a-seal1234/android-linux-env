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

    @Test
    fun termuxVaCodecBridgeEnvExportedForLdFastKgsl() {
        // TASK-048: the LD_FAST runner must carry the termux-va variables for
        // LD_FAST + FREEDRENO_KGSL sessions (guest Mesa tva ↔ host daemon).
        val filesDir = tempFolder.newFolder("files")
        val nativeLibDir = tempFolder.newFolder("nativeLibs")
        val dirs = RuntimeDirectories(filesDir = filesDir, nativeLibDir = nativeLibDir.absolutePath)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        val rootfsDir = dirs.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        val sessionRuntimeDir = File(dirs.fakefsBaseDir, "tmp/rt")

        val runner = LdFastRunner(dirs = dirs, kgslNodeChecker = { true })
        val cmd = runner.buildLaunchCommand(profile, sessionRuntimeDir)

        assertEquals("termuxva", cmd.environment["LIBVA_DRIVER_NAME"])
        assertEquals("1", cmd.environment["TERMUX_VA_BRIDGE"])
        assertEquals("kgsl", cmd.environment["TERMUX_VA_GPU_BACKEND"])
        assertEquals("/tmp/termux-va/termux-va.sock", cmd.environment["TERMUX_VA_SOCKET"])
        assertEquals("/dev/kgsl-3d0", cmd.environment["MOZ_DRM_DEVICE"])
    }

    @Test
    fun tvaShimAppendedToLdPreloadStrictlyAfterVfsPreloadWhenPresent() {
        // TASK-048: the libtva_drm_shim_wayland.so interposer must be appended to
        // the global LD_PRELOAD for every LD_FAST guest app, STRICTLY AFTER
        // libvfs_preload.so (which must stay FIRST), exactly once.
        val filesDir = tempFolder.newFolder("files")
        val nativeLibDir = tempFolder.newFolder("nativeLibs")
        val dirs = RuntimeDirectories(filesDir = filesDir, nativeLibDir = nativeLibDir.absolutePath)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        val rootfsDir = dirs.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        File(rootfsDir, "usr/lib/libtva_drm_shim_wayland.so").apply {
            parentFile.mkdirs()
            writeText("stub")
        }
        val sessionRuntimeDir = File(dirs.fakefsBaseDir, "tmp/rt")

        val runner = LdFastRunner(dirs = dirs, kgslNodeChecker = { true })
        val cmd = runner.buildLaunchCommand(profile, sessionRuntimeDir)

        val preload = (cmd.environment["LD_PRELOAD"] ?: "").split(":").filter { it.isNotBlank() }
        val vfsIndex = preload.indexOfFirst { it.contains("libvfs_preload.so") }
        val shimIndex = preload.indexOfFirst { it.endsWith("libtva_drm_shim_wayland.so") }
        assertTrue("libvfs_preload.so must be present in LD_PRELOAD", vfsIndex >= 0)
        assertEquals("libtva_drm_shim_wayland.so must be appended exactly once", 1,
            preload.count { it.endsWith("libtva_drm_shim_wayland.so") })
        assertTrue("shim must come strictly after libvfs_preload.so", shimIndex > vfsIndex)
    }

    @Test
    fun vulkanIcdRedirectedToPackagedIcdAndValidatedAgainstRootfs() {
        // TASK-054: LD_FAST has no /opt/drivers/turnip bind-mount (PROOT-only).
        // EnvironmentGenerator redirects the ICD declaration to the packaged
        // freedreno ICD; the runner validates it against the rootfs: present →
        // keep; absent everywhere → drop the dangling declaration.
        val filesDir = tempFolder.newFolder("files-icd")
        val nativeLibDir = tempFolder.newFolder("nativeLibs-icd")
        val dirs = RuntimeDirectories(filesDir = filesDir, nativeLibDir = nativeLibDir.absolutePath)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        val rootfsDir = dirs.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        val sessionRuntimeDir = File(dirs.fakefsBaseDir, "tmp/rt")

        // Case A: packaged ICD present in the rootfs -> declaration kept.
        File(rootfsDir, "usr/share/vulkan/icd.d/freedreno_icd.aarch64.json").apply {
            parentFile.mkdirs()
            writeText("{}")
        }
        val runner = LdFastRunner(dirs = dirs, kgslNodeChecker = { true })
        val cmd = runner.buildLaunchCommand(profile, sessionRuntimeDir)
        assertEquals(
            "/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json",
            cmd.environment["VK_ICD_FILENAMES"]
        )
        assertEquals(
            "/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json",
            cmd.environment["VK_DRIVER_FILES"]
        )

        // Case B: no ICD file anywhere in the rootfs -> dangling declaration dropped.
        val filesDirB = tempFolder.newFolder("files-icd-missing")
        val nativeLibDirB = tempFolder.newFolder("nativeLibs-icd-missing")
        val dirsB = RuntimeDirectories(filesDir = filesDirB, nativeLibDir = nativeLibDirB.absolutePath)
        dirsB.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        val runnerB = LdFastRunner(dirs = dirsB, kgslNodeChecker = { true })
        val cmdB = runnerB.buildLaunchCommand(profile, sessionRuntimeDir)
        assertFalse(cmdB.environment.containsKey("VK_ICD_FILENAMES"))
        assertFalse(cmdB.environment.containsKey("VK_DRIVER_FILES"))
    }

    @Test
    fun tvaShimNotAppendedToLdPreloadWhenFileMissing() {
        // The shim must only be preloaded when libtva_drm_shim_wayland.so exists
        // on disk; LD_FAST apps must still launch without it.
        val filesDir = tempFolder.newFolder("files")
        val nativeLibDir = tempFolder.newFolder("nativeLibs")
        val dirs = RuntimeDirectories(filesDir = filesDir, nativeLibDir = nativeLibDir.absolutePath)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        dirs.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        val sessionRuntimeDir = File(dirs.fakefsBaseDir, "tmp/rt")

        val runner = LdFastRunner(dirs = dirs, kgslNodeChecker = { true })
        val cmd = runner.buildLaunchCommand(profile, sessionRuntimeDir)

        val preload = cmd.environment["LD_PRELOAD"] ?: ""
        assertTrue(preload.contains("libvfs_preload.so"))
        assertFalse(preload.contains("libtva_drm_shim_wayland.so"))
    }

    @Test
    fun firefoxVaApiSystemFixMaterializedAtSessionEnsure() {
        // TASK-054 round 7: every LD_FAST session start must (re-)materialize
        // the system-wide Firefox VA-API artifacts into the rootfs (idempotent
        // session-ensure pass beside the rice shims).
        val filesDir = tempFolder.newFolder("files-vaapi")
        val nativeLibDir = tempFolder.newFolder("nativeLibs-vaapi")
        val dirs = RuntimeDirectories(filesDir = filesDir, nativeLibDir = nativeLibDir.absolutePath)
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        val rootfsDir = dirs.getRootfsDir(profile.distro.rootfsId).apply { mkdirs() }
        val sessionRuntimeDir = File(dirs.fakefsBaseDir, "tmp/rt")

        val runner = LdFastRunner(dirs = dirs, kgslNodeChecker = { true })
        runner.buildLaunchCommand(profile, sessionRuntimeDir)

        assertTrue(File(rootfsDir, "usr/local/bin/alw-wrap-firefox-gfxtest").isFile)
        assertTrue(File(rootfsDir, "etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook").isFile)
        assertTrue(File(rootfsDir, "usr/lib/firefox/defaults/pref/alw-autoconfig.js").isFile)
        assertTrue(File(rootfsDir, "usr/lib/firefox/alw-vaapi.cfg").isFile)
    }
}
