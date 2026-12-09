package com.alw.workstation.core.proot

import android.util.Log
import com.alw.workstation.core.proot.driver.AngleBundleManager
import com.alw.workstation.core.proot.fakefs.FakeFsManager
import com.alw.workstation.core.proot.shim.AlwFpsShellGenerator
import com.alw.workstation.core.proot.shim.RiceShimGenerator
import com.alw.workstation.core.session.ConfigSynthesizer
import com.alw.workstation.core.session.EnvironmentGenerator
import com.alw.workstation.core.session.model.StackProfile
import java.io.File

/**
 * Isolated `ld_fast` execution profile runner (TASK-041).
 *
 * Eliminates PRoot `ptrace` syscall overhead for dynamic `aarch64-unknown-linux-gnu`
 * binaries by invoking `ld-linux-aarch64.so.1` (staged in `nativeLibraryDir/lib_ld_fast.so`
 * for Android targetSdk >= 29 W^X compliance) with `libvfs_preload.so` in `LD_PRELOAD`.
 *
 * Keeps `ProotRunner` completely untouched for zero regression; static ELF binaries
 * automatically fall back to `ALW_PROOT_BIN` inside `libvfs_preload.c`.
 */
class LdFastRunner(
    private val dirs: RuntimeDirectories,
    private val ldFastLinkerPath: String = File(dirs.nativeLibDir, "lib_ld_fast.so").absolutePath,
    private val prootBinaryPath: String = dirs.prootLibPath,
    private val kgslNodeChecker: (String) -> Boolean = { File(it).exists() },
    private val fakeFsManager: FakeFsManager = FakeFsManager(dirs),
    private val angleBundleManager: AngleBundleManager = AngleBundleManager(dirs),
    val contributors: List<ProotLaunchContributor> = listOf(
        CorePinningContributor(dirs),
        FuseSymlinkContributor(dirs, useHostDbPath = true),
        AngleBundleContributor(dirs, angleBundleManager)
    )
) {
    companion object {
        private const val TAG = "ALW::LdFastRunner"
        private const val DEFAULT_PRELOAD_GUEST_PATH = "/usr/lib/libvfs_preload.so"
    }

    /**
     * Builds a LaunchCommand targeting the profile's desktop compositor or custom session
     * using the patched/staged dynamic linker and `libvfs_preload.so`.
     */
    fun buildLaunchCommand(
        profile: StackProfile,
        sessionRuntimeDir: File,
        customExecCommand: String? = null,
        customArgs: List<String>? = null
    ): ProotRunner.LaunchCommand {
        dirs.ensureDirectoriesExist()
        val rootfsDir = dirs.getRootfsDir(profile.distro.rootfsId)
        fakeFsManager.materialize()

        if (!sessionRuntimeDir.exists()) {
            sessionRuntimeDir.mkdirs()
        }
        val sessionPulseDir = File(sessionRuntimeDir, "pulse")
        if (!sessionPulseDir.exists()) {
            sessionPulseDir.mkdirs()
        }

        // Materialize synthesized session config inside FakeFS /tmp
        val isHyprlandSession = profile.compositor.type == StackProfile.CompositorType.HYPRLAND
        val sessionConfigPath = if (isHyprlandSession) "/tmp/android-session.lua"
        else profile.compositor.sessionConfigPath
        if (profile.compositor.configMode == StackProfile.ConfigMode.WRAP_AND_OVERRIDE) {
            val sessionConfigFile = File(fakeFsManager.tmpDir, File(sessionConfigPath).name)
            sessionConfigFile.writeText(
                if (isHyprlandSession) ConfigSynthesizer.synthesizeHyprlandSessionConfig(profile)
                else "# Session override for ${profile.compositor.type}\n"
            )
        }

        // Materialize shims and FPS pill
        RiceShimGenerator.installShims(File(rootfsDir, "usr/local/bin"))
        RiceShimGenerator.installEnvShims(File(rootfsDir, "etc/alw/env.d"))
        // TASK-054 round 7: system-wide Firefox VA-API fix — gfxtest wrapper
        // installer + pacman PostTransaction hook + AutoConfig vendor prefs;
        // idempotent, wraps gfxtest immediately when Firefox is installed.
        RiceShimGenerator.installFirefoxVaApiSystemFixes(rootfsDir)
        AlwFpsShellGenerator.deploy(
            rootfsDir,
            listOf("home/${profile.distro.defaultUser}", "root")
        )

        // Check KGSL accessibility with safe LLVMPIPE fallback
        val isKgslAccessible = kgslNodeChecker(profile.gpu.kgslNode)
        val requiresKgsl = profile.gpu.driverMode != StackProfile.DriverMode.LLVMPIPE
        if (requiresKgsl && !isKgslAccessible) {
            Log.w(TAG, "KGSL node ${profile.gpu.kgslNode} inaccessible; falling back to LLVMPIPE.")
        }

        val env = if (requiresKgsl && !isKgslAccessible) {
            val fallbackProfile = profile.copy(
                gpu = profile.gpu.copy(
                    driverMode = StackProfile.DriverMode.LLVMPIPE,
                    mesaLoaderOverride = "llvmpipe"
                )
            )
            EnvironmentGenerator.generateEnvironment(fallbackProfile, sessionRuntimeDir).toMutableMap().apply {
                put("LIBGL_ALWAYS_SOFTWARE", "1")
                put("MESA_LOADER_DRIVER_OVERRIDE", "llvmpipe")
                put("GALLIUM_DRIVER", "llvmpipe")
                remove("VK_ICD_FILENAMES")
                remove("VK_DRIVER_FILES")
            }
        } else {
            EnvironmentGenerator.generateEnvironment(profile, sessionRuntimeDir).toMutableMap()
        }

        // TASK-048: hardware codec bridge env for LD_FAST + FREEDRENO_KGSL sessions.
        // (Idempotent with EnvironmentGenerator's export; guarantees the LD_FAST
        // runner always carries the termux-va variables even when the profile's
        // backend/driver combination is not yet persisted.)
        if (profile.executionBackend == StackProfile.ExecutionBackend.LD_FAST &&
            profile.gpu.driverMode == StackProfile.DriverMode.FREEDRENO_KGSL
        ) {
            env["LIBVA_DRIVER_NAME"] = "termuxva"
            env["TERMUX_VA_BRIDGE"] = "1"
            env["TERMUX_VA_GPU_BACKEND"] = "kgsl"
            env["TERMUX_VA_SOCKET"] = "/tmp/termux-va/termux-va.sock"
            // Firefox/Chromium DRM path: point glxtest/DRM at the Adreno KGSL node.
            env["MOZ_DRM_DEVICE"] = "/dev/kgsl-3d0"
        }

        // Apply non-sandbox contributors (core pinning, ANGLE bundle)
        val sortedContributors = contributors.sortedBy { it.priority }
        for (contributor in sortedContributors) {
            env.putAll(contributor.extraEnvVars(profile, dirs))
        }

        // TASK-054: the exported Vulkan ICD must exist in the rootfs. LD_FAST has
        // no /opt/drivers/turnip bind-mount (PROOT-only); EnvironmentGenerator
        // already redirects LD_FAST sessions to the packaged ICD, but if even
        // that file is missing on a bare rootfs, drop the declaration so the
        // Vulkan loader falls back to its default ICD discovery instead of
        // failing on a dangling path.
        sanitizeVulkanIcdEnv(env, rootfsDir)

        // Resolve target command
        val execCmd = when {
            customExecCommand != null -> customExecCommand
            profile.compositor.execCommand == "Hyprland" &&
                profile.compositor.type == StackProfile.CompositorType.HYPRLAND -> "start-hyprland"
            else -> profile.compositor.execCommand
        }
        val execArgs = (customArgs ?: profile.compositor.extraArgs).toMutableList()
        if (isHyprlandSession && customExecCommand == null) {
            val configFlag = execArgs.indexOf("-c")
            if (configFlag >= 0 && configFlag + 1 < execArgs.size) {
                execArgs[configFlag + 1] = sessionConfigPath
            } else {
                execArgs.addAll(0, listOf("-c", sessionConfigPath))
            }
        }
        if (customExecCommand == null &&
            (execCmd == "Hyprland" || execCmd == "start-hyprland" ||
                profile.compositor.type == StackProfile.CompositorType.HYPRLAND) &&
            !execArgs.contains("--i-am-really-stupid")
        ) {
            execArgs.add("--i-am-really-stupid")
        }

        val guestArgv = mutableListOf<String>()
        if (customExecCommand == null && execCmd != "startplasma-wayland" && !execCmd.contains("dbus-run-session")) {
            val targetGuest = resolveGuestBinary(execCmd, rootfsDir)
            val innerArgs = buildList {
                add(targetGuest)
                if (execCmd == "start-hyprland") add("--")
                addAll(execArgs)
            }.joinToString(" ") { "'${it.replace("'", "'\\''")}'" }
            guestArgv.add("/usr/bin/bash")
            guestArgv.add("-c")
            guestArgv.add(
                "dbus-daemon --session --fork --address=unix:path=/tmp/rt/dbus.sock >/dev/null 2>&1 || true; " +
                    "export DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/rt/dbus.sock; " +
                    "exec $innerArgs"
            )
        } else {
            guestArgv.add(resolveGuestBinary(execCmd, rootfsDir))
            if (execCmd == "start-hyprland") {
                guestArgv.add("--")
            }
            guestArgv.addAll(execArgs)
        }

        val targetVirtualPath = guestArgv.first()
        val targetHostPath = resolveHostSymlink(rootfsDir, targetVirtualPath)

        // Resolve libvfs_preload.so (avoid double-loading libnosandbox.so since libvfs_preload handles unshare/setns/prctl)
        val preloadHostPath = File(rootfsDir, DEFAULT_PRELOAD_GUEST_PATH.removePrefix("/")).absolutePath
        val existingPreload = env["LD_PRELOAD"]
            ?.split(":")
            ?.filter { it.isNotBlank() && !it.contains("libnosandbox.so") && !it.contains("libvfs_preload.so") }
            ?: emptyList()
        env["LD_PRELOAD"] = (listOf(preloadHostPath) + existingPreload).joinToString(":")

        // TASK-048: global termuxva libdrm/Wayland interposer for all LD_FAST guest
        // apps (ffmpeg, mpv, kdenlive, firefox, obs, vlc). Appended STRICTLY AFTER
        // libvfs_preload.so (which must stay FIRST) and only when the shim exists
        // on disk, so apps inherit HW VA-API decode+encode without manual LD_PRELOAD.
        // RiceShimGenerator's FIREFOX_SHIM guard keeps the shim from being
        // duplicated when the Firefox wrapper re-exports LD_PRELOAD.
        if (profile.executionBackend == StackProfile.ExecutionBackend.LD_FAST &&
            profile.gpu.driverMode == StackProfile.DriverMode.FREEDRENO_KGSL
        ) {
            val tvaShimHostPath = File(rootfsDir, "usr/lib/libtva_drm_shim_wayland.so").absolutePath
            val currentPreload = env["LD_PRELOAD"]
                ?.split(":")
                ?.filter { it.isNotBlank() }
                ?: emptyList()
            if (File(tvaShimHostPath).isFile && !currentPreload.contains(tvaShimHostPath)) {
                env["LD_PRELOAD"] = (currentPreload + tvaShimHostPath).joinToString(":")
            }
        }

        // Configure ld_fast runtime variables
        env["ALW_LD_FAST_ROOT"] = rootfsDir.absolutePath
        env["ALW_LD_FAST_FAKEFS"] = fakeFsManager.baseDir.absolutePath
        env["ALW_LD_FAST_RUNTIME"] = sessionRuntimeDir.absolutePath
        env["ALW_LD_FAST_LD"] = ldFastLinkerPath
        env["ALW_PROOT_BIN"] = prootBinaryPath
        env["MOZ_DISABLE_CONTENT_SANDBOX"] = "1"
        env["MOZ_DISABLE_RDD_SANDBOX"] = "1"
        env["MOZ_DISABLE_GMP_SANDBOX"] = "1"
        env["MOZ_ENABLE_WAYLAND"] = "1"
        env["ALW_LD_FAST_EXE"] = targetVirtualPath
        env["ALW_LD_FAST_ACTIVE"] = "1"
        env["ALW_DISABLE_NOSANDBOX"] = "1"
        env["GLIBC_TUNABLES"] = "glibc.pthread.rseq=0"
        val xkbDir = File(rootfsDir, "usr/share/xkeyboard-config-2")
        if (xkbDir.isDirectory) {
            env["XKB_CONFIG_ROOT"] = xkbDir.absolutePath
        }
        // glibc's locale loader stats the *host* path (internal, non-interposable
        // calls), so LOCPATH must point at the host rootfs rather than the
        // guest-visible /usr/lib/locale. Without it setlocale("C.UTF-8") fails and
        // terminals like foot refuse to start.
        val localeDir = File(rootfsDir, "usr/lib/locale")
        if (localeDir.isDirectory) {
            env["LOCPATH"] = localeDir.absolutePath
        }
        val libPath = resolveLibraryPaths(rootfsDir)
        env["LD_LIBRARY_PATH"] = libPath
        env["ALW_LD_FAST_LIBPATH"] = libPath

        val args = mutableListOf(
            "--library-path", libPath,
            "--inhibit-cache",
            "--argv0", targetVirtualPath,
            targetHostPath
        )
        args.addAll(guestArgv.drop(1))

        return ProotRunner.LaunchCommand(
            binary = ldFastLinkerPath,
            arguments = args,
            environment = env,
            workingDir = rootfsDir
        )
    }

    /**
     * TASK-054: drop or redirect a dangling VK_ICD_FILENAMES/VK_DRIVER_FILES
     * declaration. The env carries guest-visible paths; existence is validated
     * against [rootfsDir] (the host root the LD_FAST guest VFS exposes).
     */
    private fun sanitizeVulkanIcdEnv(env: MutableMap<String, String>, rootfsDir: File) {
        val icd = env["VK_ICD_FILENAMES"] ?: return
        fun exists(guestPath: String) = File(rootfsDir, guestPath.removePrefix("/")).isFile
        val fallback = EnvironmentGenerator.PACKAGED_FREEDRENO_ICD
        if (exists(icd)) return
        if (fallback != icd && exists(fallback)) {
            env["VK_ICD_FILENAMES"] = fallback
            env["VK_DRIVER_FILES"] = fallback
        } else {
            env.remove("VK_ICD_FILENAMES")
            env.remove("VK_DRIVER_FILES")
        }
    }

    private fun resolveLibraryPaths(rootfsDir: File): String {
        val paths = linkedSetOf(
            File(rootfsDir, "etc/alw/ld_fast").absolutePath,
            File(rootfsDir, "usr/lib").absolutePath,
            File(rootfsDir, "usr/lib/pulseaudio").absolutePath,
            File(rootfsDir, "usr/lib/libproxy").absolutePath,
            File(rootfsDir, "lib").absolutePath
        )
        val confFiles = mutableListOf<File>()
        listOf("etc/ld.so.conf.d", "usr/lib/ld.so.conf.d").forEach { rel ->
            File(rootfsDir, rel).listFiles { f -> f.isFile && f.name.endsWith(".conf") }
                ?.sortedBy { it.name }
                ?.let { confFiles.addAll(it) }
        }
        val mainConf = File(rootfsDir, "etc/ld.so.conf")
        if (mainConf.isFile) confFiles.add(mainConf)

        for (conf in confFiles) {
            runCatching {
                conf.forEachLine { raw ->
                    val line = raw.substringBefore('#').trim()
                    if (line.startsWith("/")) {
                        val hostDir = File(rootfsDir, line.removePrefix("/"))
                        if (hostDir.isDirectory) {
                            paths.add(hostDir.absolutePath)
                        }
                    }
                }
            }
        }
        return paths.joinToString(":")
    }

    private fun resolveHostSymlink(rootfsDir: File, guestPath: String): String {
        var current = File(rootfsDir, guestPath.removePrefix("/"))
        for (hop in 0 until 16) {
            val nioPath = current.toPath()
            if (!java.nio.file.Files.isSymbolicLink(nioPath)) break
            val target = java.nio.file.Files.readSymbolicLink(nioPath).toString()
            current = if (target.startsWith("/")) {
                File(rootfsDir, target.removePrefix("/"))
            } else {
                File(current.parentFile ?: rootfsDir, target)
            }
        }
        return current.absolutePath
    }

    private fun resolveGuestBinary(cmd: String, rootfsDir: File): String {
        if (cmd.startsWith("/")) return cmd
        val searchDirs = listOf("/usr/local/bin", "/usr/bin", "/bin", "/usr/local/sbin", "/usr/sbin")
        for (dir in searchDirs) {
            if (File(rootfsDir, "${dir.removePrefix("/")}/$cmd").exists()) {
                return "$dir/$cmd"
            }
        }
        return "/usr/bin/$cmd"
    }

    fun onProcessSpawned(pid: Long, profile: StackProfile) {
        contributors.sortedBy { it.priority }.forEach { contributor ->
            contributor.onProcessSpawned(pid, profile)
        }
    }
}
