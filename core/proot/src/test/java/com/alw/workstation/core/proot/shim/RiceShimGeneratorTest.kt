package com.alw.workstation.core.proot.shim

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class RiceShimGeneratorTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    private lateinit var targetDir: File

    @Before
    fun setUp() {
        targetDir = tempFolder.newFolder("local_bin")
    }

    @Test
    fun testInstallShimsCreatesAllRequiredFiles() {
        RiceShimGenerator.installShims(targetDir)

        val expectedShims = listOf(
            "startplasma-wayland",
            "plasma-session-start",
            "systemctl",
            "service",
            "loginctl",
            "org_kde_powerdevil",
            "upowerd",
            "udisksd",
            "pkexec",
            "fakeroot",
            "makepkg",
            "sudo",
            "alw-firefox",
            "firefox",
            "alw-app-exec",
            "xdg-open",
            "alw-host-query",
            "kitty",
            "brightnessctl",
            "wpctl",
            "pamixer",
            "nmcli"
        )

        for (shimName in expectedShims) {
            val file = File(targetDir, shimName)
            assertTrue("$shimName shim must exist", file.isFile)
            assertTrue("$shimName shim must be executable", file.canExecute())
        }
    }

    @Test
    fun testStartPlasmaWaylandShimContent() {
        val content = RiceShimGenerator.STARTPLASMA_WAYLAND_SHIM
        assertTrue(content.contains("kwin_wayland"))
        assertTrue(content.contains("plasma-session-start"))
        assertTrue(content.contains("XDG_RUNTIME_DIR"))

        val sessionContent = RiceShimGenerator.PLASMA_SESSION_START_SHIM
        assertTrue(sessionContent.contains("plasmashell &"))
        assertTrue(sessionContent.contains("konsole"))
    }

    @Test
    fun testGuiRunShimOffersFreedrenoBackend() {
        val guiRun = RiceShimGenerator.ALW_GUI_RUN_SHIM
        assertTrue(guiRun.contains("/etc/alw/env.d/*.sh"))

        val shim = RiceShimGenerator.RENDERER_ENV_SHIM

        // freedreno renders GL/GLES directly on /dev/kgsl-3d0 (no Vulkan/Zink layer),
        // while ANGLE and Zink stay selectable through the same variable.
        assertTrue(shim.contains("freedreno)"))
        assertTrue(shim.contains("export MESA_LOADER_DRIVER_OVERRIDE=kgsl"))
        assertTrue(shim.contains("export GALLIUM_DRIVER=kgsl"))
        // Linear sysmem rendering is required by the bridge's dma-buf upload path.
        assertTrue(shim.contains("FD_MESA_DEBUG"))
        assertTrue(shim.contains("sysmem,noubwc"))
        assertTrue(shim.contains("ALW_GL_BACKEND=zink"))
        assertTrue(shim.contains("ANGLE_DEFAULT_PLATFORM=vulkan"))
    }

    @Test
    fun testKittyShimDisablesBrokenKittenPaths() {
        val shim = RiceShimGenerator.KITTY_SHIM
        // Go `kitten __watch_conf__` stats the virtual config path and aborts with
        // "No directories to watch provided"; `kitten run-shell` execs /bin/sh
        // through bionic. Both options keep kitty on the ld_fast exec router.
        assertTrue(shim.contains("auto_reload_config=-1"))
        assertTrue(shim.contains("shell_integration=disabled"))
        // Must not override explicit user flags.
        assertTrue(shim.contains("has_reload"))
        assertTrue(shim.contains("has_si"))
        // Pass-through for informational invocations.
        assertTrue(shim.contains("--version"))
        // `+*` entry points (e.g. `kitty +runpy`) must pass straight through to
        // the real kitty without option injection.
        assertTrue(shim.contains("case \"\$1\" in"))
        assertTrue(shim.contains("+*) exec /usr/bin/kitty \"\$@\""))
        // Arguments must stay quoted so values with spaces survive the shim.
        assertTrue(shim.contains("for a in \"\$@\""))
        assertFalse(shim.contains("for a in \$@"))
        assertFalse(shim.contains("set -- \$@"))
    }

    @Test
    fun testKittyShimStartsInHomeDirectory() {
        val shim = RiceShimGenerator.KITTY_SHIM
        // TASK-050 AC-04: the session tree inherits the host profile root as
        // CWD; the shim must move to $HOME before exec so every terminal
        // (keybind, menu, manual spawn) starts its shell in /home/alw.
        assertTrue(shim.contains("cd \"\$HOME\""))
        // The cd must be guarded: never fail the shim when HOME is unset or
        // missing (fresh provisioning before useradd).
        assertTrue(shim.contains("[ -n \"\$HOME\" ]"))
        assertTrue(shim.contains("[ -d \"\$HOME\" ]"))
        assertTrue(shim.contains("2>/dev/null || true"))
        // The guard must run before the first exec path.
        val cdIdx = shim.indexOf("cd \"\$HOME\"")
        val firstExecIdx = shim.indexOf("exec /usr/bin/kitty")
        assertTrue(cdIdx in 0 until firstExecIdx)
    }

    @Test
    fun testInstallEnvShims() {
        val envDir = tempFolder.newFolder("env_d")
        RiceShimGenerator.installEnvShims(envDir)

        val rendererFile = File(envDir, "10-alw-renderer.sh")
        assertTrue("10-alw-renderer.sh must exist", rendererFile.isFile)
        val content = rendererFile.readText()
        assertTrue(content.contains("freedreno)"))
        assertTrue(content.contains("ALW_GL_BACKEND"))

        val nosandboxFile = File(envDir, "20-alw-nosandbox.sh")
        assertTrue("20-alw-nosandbox.sh must exist", nosandboxFile.isFile)
        val nosandboxContent = nosandboxFile.readText()
        assertTrue(nosandboxContent.contains("MOZ_DISABLE_CONTENT_SANDBOX=1"))
        assertTrue(nosandboxContent.contains("QTWEBENGINE_DISABLE_SANDBOX=1"))
        assertTrue(nosandboxContent.contains("ELECTRON_OZONE_PLATFORM_HINT=wayland"))
        assertTrue(nosandboxContent.contains("/dev/shm"))
        assertTrue(nosandboxContent.contains("libnosandbox.so"))

        val runtimeFile = File(envDir, "30-alw-runtime.sh")
        assertTrue("30-alw-runtime.sh must exist", runtimeFile.isFile)
        val runtimeContent = runtimeFile.readText()
        assertTrue(runtimeContent.contains("MALLOC_ARENA_MAX=2"))
        assertTrue(runtimeContent.contains("taskset -p 0xf8"))

        val etcAlwDir = envDir.parentFile ?: envDir
        val cFile = File(etcAlwDir, "libnosandbox.c")
        assertTrue("libnosandbox.c must exist in /etc/alw", cFile.isFile)
        val cContent = cFile.readText()
        assertTrue(cContent.contains("PR_SET_SECCOMP"))
        assertTrue(cContent.contains("CLONE_NEWUSER"))
        assertTrue(cContent.contains("unshare"))
    }

    @Test
    fun testChromiumElectronWrappers() {
        RiceShimGenerator.installShims(targetDir)

        for (bin in RiceShimGenerator.CHROMIUM_ELECTRON_BINARIES) {
            val wrapperFile = File(targetDir, bin)
            assertTrue("$bin wrapper must exist in /usr/local/bin", wrapperFile.isFile)
            assertTrue("$bin wrapper must be executable", wrapperFile.canExecute())
            val content = wrapperFile.readText()
            assertTrue(content.contains("--no-sandbox"))
            assertTrue(content.contains("--disable-dev-shm-usage"))
            assertTrue(content.contains("ELECTRON_OZONE_PLATFORM_HINT"))
        }
    }

    @Test
    fun testChromiumWrapperEnablesAsyncDnsOnLdFast() {
        val wrapper = RiceShimGenerator.generateChromiumWrapper("chromium")
        // Under LD_FAST, glibc's resolver is un-interposable, so Chromium must use
        // its own AsyncDns client (reads resolv.conf via open(), which the preload
        // translates). Otherwise pages never load: ERR_NAME_NOT_RESOLVED.
        assertTrue(wrapper.contains("--enable-features=AsyncDns"))
        assertTrue(wrapper.contains("ALW_LD_FAST_ACTIVE"))
        // PRoot relies on ptrace instead; the flag is guarded so it stays untouched.
        assertTrue(wrapper.contains("chromium|google-chrome"))
    }

    @Test
    fun testRiceHostShimsContent() {
        val query = RiceShimGenerator.ALW_HOST_QUERY_SHIM
        assertTrue(query.contains("/alw-host.sock"))
        assertTrue(query.contains("python3"))
        assertTrue(query.contains("AF_UNIX"))

        val brightness = RiceShimGenerator.BRIGHTNESSCTL_SHIM
        assertTrue(brightness.contains("/sys/class/backlight/alw_backlight"))
        assertTrue(brightness.contains("alw-host-query \"brightness set"))
        assertTrue(brightness.contains("alw_backlight,backlight,"))
        assertTrue(brightness.contains("max)"))

        val wpctl = RiceShimGenerator.WPCTL_SHIM
        assertTrue(wpctl.contains("get-volume"))
        assertTrue(wpctl.contains("[MUTED]"))
        assertTrue(wpctl.contains("set-mute"))
        assertTrue(wpctl.contains("alw-host-query \"volume"))

        val pamixer = RiceShimGenerator.PAMIXER_SHIM
        assertTrue(pamixer.contains("--get-volume"))
        assertTrue(pamixer.contains("--get-mute"))
        assertTrue(pamixer.contains("volume step"))

        val nmcli = RiceShimGenerator.NMCLI_SHIM
        assertTrue(nmcli.contains("alw-host-query \"network\""))
        assertTrue(nmcli.contains("yes:\$SSID"))
        assertTrue(nmcli.contains("STATE"))

        val xdgOpen = RiceShimGenerator.XDG_OPEN_SHIM
        assertTrue(xdgOpen.contains("alw-host-query \"open"))
    }

    @Test
    fun testSystemctlShimHandlesPowerVerbs() {
        val content = RiceShimGenerator.SYSTEMCTL_SHIM
        assertTrue(content.contains("poweroff|reboot|suspend|hibernate"))
        assertTrue(content.contains("is-system-running"))
        assertTrue(content.contains("handled by the Android host"))
    }

    @Test
    fun testLoginctlShimContent() {
        val content = RiceShimGenerator.LOGINCTL_SHIM
        assertTrue(content.contains("Active=yes"))
        assertTrue(content.contains("State=active"))
        assertTrue(content.contains("Type=wayland"))
        assertTrue(content.contains("exit 0"))
    }

    @Test
    fun testPkexecShimContent() {
        val content = RiceShimGenerator.PKEXEC_SHIM
        assertTrue(content.contains("exec \"$@\""))
    }

    @Test
    fun testXdgOpenShimContent() {
        val content = RiceShimGenerator.XDG_OPEN_SHIM
        assertTrue(content.contains("am start -a android.intent.action.VIEW"))
    }

    @Test
    fun testExitZeroStubContent() {
        val content = RiceShimGenerator.EXIT_ZERO_STUB
        assertTrue(content.contains("exit 0"))
    }

    @Test
    fun testSystemctlShimContent() {
        val content = RiceShimGenerator.SYSTEMCTL_SHIM
        assertTrue(content.contains("GUI_DAEMONS=\"waybar swaync mako swww-daemon pipewire wireplumber ags plasma-plasmashell plasma-xdg-desktop-portal-kde\""))
        assertTrue(content.contains("HARDWARE_DAEMONS=\"NetworkManager bluetooth ufw powerdevil upower udisks2\""))
        assertTrue(content.contains("autostart.conf"))
        assertTrue(content.contains("exec-once ="))
        assertTrue(content.contains("--user"))
        assertTrue(content.contains("exit 0"))
    }

    @Test
    fun testFakerootShimContent() {
        val content = RiceShimGenerator.FAKEROOT_SHIM
        assertTrue(content.contains("fakeroot-tcp"))
        assertTrue(content.contains("exec fakeroot-tcp \"$@\""))
    }

    @Test
    fun testMakepkgShimContent() {
        val content = RiceShimGenerator.MAKEPKG_SHIM
        assertTrue(content.contains("-A"))
        assertTrue(content.contains("--ignorearch"))
        assertTrue(content.contains("exec \"\$REAL_MAKEPKG\" -A \"\$@\""))
    }

    @Test
    fun testSudoShimContent() {
        val content = RiceShimGenerator.SUDO_SHIM
        assertTrue(content.contains("exec \"\$@\""))
    }

    @Test
    fun testAlwAppExecShimContent() {
        val content = RiceShimGenerator.ALW_APP_EXEC_SHIM
        assertTrue(content.contains("app_spawn"))
        assertTrue(content.contains("alw-host.sock"))
        assertTrue(content.contains("ALW_ISOLATED"))
        assertTrue(content.contains("exec alw-gui-run \"$@\""))
    }

    @Test
    fun testAlwAppExecShimBypassesAppSpawnUnderLdFast() {
        // TASK-054: PRoot app_spawn isolation is strictly for
        // ExecutionBackend.PROOT profiles. Under LD_FAST (ALW_LD_FAST_ACTIVE=1)
        // the socket gate must stay closed so wrapped desktop apps fall through
        // to alw-gui-run and exec inside the current LD_FAST session instead of
        // being dragged into a slow PRoot domain.
        val content = RiceShimGenerator.ALW_APP_EXEC_SHIM
        assertTrue(content.contains("[ -z \"\$ALW_LD_FAST_ACTIVE\" ]"))
        // The gate must combine all three conditions on one line.
        assertTrue(
            content.contains(
                "[ -S \"\$SOCK\" ] && [ -z \"\$ALW_ISOLATED\" ] && [ -z \"\$ALW_LD_FAST_ACTIVE\" ]"
            )
        )
        // Fallback remains the in-session direct exec.
        assertTrue(content.contains("exec alw-gui-run \"$@\""))
    }

    @Test
    fun testChromiumWrapperDelegatesToAlwAppExec() {
        val content = RiceShimGenerator.generateChromiumWrapper("code")
        assertTrue(content.contains("/usr/local/bin/alw-app-exec"))
        assertTrue(content.contains("ALW_ISOLATED"))
        assertTrue(content.contains("--no-sandbox"))
        assertTrue(content.contains("--disable-dev-shm-usage"))
        // TASK-054 regression guard: the wrapper must NOT export ALW_ISOLATED before
        // delegating — alw-app-exec's app_spawn socket gate requires it unset, and
        // ProotAppLauncher injects ALW_ISOLATED=1 inside the isolated spawn itself.
        assertFalse(content.contains("export ALW_ISOLATED=1"))
    }

    @Test
    fun testFirefoxShimDelegatesToAlwAppExec() {
        val content = RiceShimGenerator.FIREFOX_SHIM
        assertTrue(content.contains("/usr/local/bin/alw-app-exec"))
        assertTrue(content.contains("ALW_ISOLATED"))
        assertTrue(content.contains("MOZ_DISABLE_CONTENT_SANDBOX=1"))
        // TASK-054 regression guard (see testChromiumWrapperDelegatesToAlwAppExec).
        assertFalse(content.contains("export ALW_ISOLATED=1"))
    }

    /**
     * TASK-048: the Firefox wrapper must export MOZ_DRM_DEVICE=/dev/kgsl-3d0 and
     * append libtva_drm_shim_wayland.so to LD_PRELOAD (preserving libvfs_preload.so
     * FIRST), scoped to Firefox only — never added globally to Hyprland.
     */
    @Test
    fun testFirefoxShimExportsDrmDeviceAndAppendsTvaShim() {
        val content = RiceShimGenerator.FIREFOX_SHIM
        // MOZ_DRM_DEVICE=/dev/kgsl-3d0 exported when TERMUX_VA_BRIDGE=1 or the
        // KGSL node exists.
        assertTrue(content.contains("MOZ_DRM_DEVICE=/dev/kgsl-3d0"))
        assertTrue(content.contains("TERMUX_VA_BRIDGE"))
        assertTrue(content.contains("/dev/kgsl-3d0"))
        // The termuxva libdrm interposer appended to LD_PRELOAD (host rootfs path
        // when ALW_LD_FAST_ROOT is set, guest path fallback).
        assertTrue(content.contains("libtva_drm_shim_wayland.so"))
        assertTrue(content.contains("ALW_LD_FAST_ROOT"))
        assertTrue(content.contains("/usr/lib/libtva_drm_shim_wayland.so"))
        // Idempotent: only append when the file exists and is not already present.
        assertTrue(content.contains("-f"))
        assertTrue(content.contains("LD_PRELOAD"))
        // TASK-054: the dedup case must colon-pad BOTH ends so a shim entry at the
        // HEAD of LD_PRELOAD (as preloaded by ProotRunner in isolated spawns) also
        // matches and is not duplicated.
        assertTrue(content.contains("case \":\${LD_PRELOAD:-}:\" in"))
        // Scoped to Firefox only: the renderer env shim must NOT carry the tva shim.
        assertFalse(RiceShimGenerator.RENDERER_ENV_SHIM.contains("libtva_drm_shim_wayland.so"))
        assertFalse(RiceShimGenerator.NOSANDBOX_ENV_SHIM.contains("libtva_drm_shim_wayland.so"))
    }

    /**
     * TASK-054 round 7: the gfxtest wrapper must reproduce the device-verified
     * patch logic (Xiaomi Pad 8, 2026-12-09 — about:support HW decode/encode
     * green): non-glx probes pass straight through; the glx probe's report is
     * patched (MESA_ACCELERATED FALSE->TRUE + DRM_RENDERDEVICE append), handed
     * back on the original -f descriptor, and the pristine exit code preserved.
     */
    @Test
    fun testAlwGfxtestWrapperScriptContent() {
        val wrapper = RiceShimGenerator.ALW_GFXTEST_WRAPPER
        // Non-glx invocations exec the pristine binary untouched.
        assertTrue(wrapper.contains("exec /usr/lib/firefox/gfxtest.real \"\$@\""))
        // glx probe: the -f <fd> output descriptor is stripped and remembered
        // (the $# -ge 2 guard keeps a trailing bare -f from looping the shift).
        assertTrue(wrapper.contains("out_fd=\"\$2\""))
        assertTrue(wrapper.contains("[ \$# -ge 2 ]"))
        // MESA_ACCELERATED FALSE -> TRUE patch on the adjacent value line.
        assertTrue(wrapper.contains("/^MESA_ACCELERATED\$/"))
        assertTrue(wrapper.contains("s/^FALSE\$/TRUE/"))
        // DRM_RENDERDEVICE /dev/kgsl-3d0 appended when the probe omits it.
        assertTrue(wrapper.contains("^DRM_RENDERDEVICE\$"))
        assertTrue(wrapper.contains("/dev/kgsl-3d0"))
        // Patched report goes back on the original fd (stdout without -f)...
        assertTrue(wrapper.contains(">&\$out_fd"))
        assertTrue(wrapper.contains("printf \"%s\\n\" \"\$patched\""))
        // ...and the pristine exit code is preserved.
        assertTrue(wrapper.contains("exit \$rc"))
    }

    @Test
    fun testAlwWrapFirefoxGfxtestHelperContent() {
        val helper = RiceShimGenerator.ALW_WRAP_FIREFOX_GFXTEST
        // No-op while Firefox is absent or already wrapped (non-ELF payload).
        assertTrue(helper.contains("[ -f \"\$GFXTEST\" ] || exit 0"))
        assertTrue(helper.contains("od -An -tx1"))
        assertTrue(helper.contains("7f454c46"))
        // Pristine ELF is moved aside and the wrapper installed in its place.
        assertTrue(helper.contains("mv \"\$GFXTEST\" \"\$REAL\""))
        assertTrue(helper.contains("/usr/lib/firefox/gfxtest.real"))
        assertTrue(helper.contains("chmod 0755 \"\$GFXTEST\""))
        // The device-verified wrapper payload is embedded verbatim.
        assertTrue(helper.contains("ALW_GFXTEST_WRAPPER_EOF"))
        assertTrue(helper.contains("MESA_ACCELERATED"))
        assertTrue(helper.contains("DRM_RENDERDEVICE"))
    }

    @Test
    fun testFirefoxGfxtestPacmanHookContent() {
        val hook = RiceShimGenerator.ALW_FIREFOX_GFXTEST_HOOK
        assertTrue(hook.contains("[Trigger]"))
        assertTrue(hook.contains("Type = Package"))
        assertTrue(hook.contains("Target = firefox"))
        assertTrue(hook.contains("Operation = Install"))
        assertTrue(hook.contains("Operation = Upgrade"))
        assertTrue(hook.contains("[Action]"))
        assertTrue(hook.contains("When = PostTransaction"))
        assertTrue(hook.contains("Exec = /usr/local/bin/alw-wrap-firefox-gfxtest"))
    }

    @Test
    fun testFirefoxAutoConfigAndVaApiCfgContent() {
        val js = RiceShimGenerator.ALW_FIREFOX_AUTOCONFIG_JS
        assertTrue(js.contains("pref(\"general.config.filename\", \"alw-vaapi.cfg\")"))
        assertTrue(js.contains("pref(\"general.config.obscure_value\", 0)"))

        val cfg = RiceShimGenerator.ALW_FIREFOX_VAAPI_CFG
        // obscure_value=0 requires the first line to be a comment.
        assertTrue(cfg.startsWith("// ALW system-wide VA-API defaults"))
        assertTrue(cfg.contains("defaultPref(\"media.hardware-video-decoding.force-enabled\", true)"))
        assertTrue(cfg.contains("defaultPref(\"media.ffmpeg.vaapi.enabled\", true)"))
        assertTrue(cfg.contains("defaultPref(\"widget.dmabuf.force-enabled\", true)"))
        assertTrue(cfg.contains("defaultPref(\"gfx.webrender.all\", true)"))
        assertTrue(cfg.contains("defaultPref(\"layers.acceleration.force-enabled\", true)"))
        assertTrue(cfg.contains("defaultPref(\"security.sandbox.gpu.level\", 0)"))
    }

    @Test
    fun testInstallFirefoxVaApiSystemFixesMaterializesAllArtifacts() {
        val rootfs = tempFolder.newFolder("rootfs_vaapi")
        RiceShimGenerator.installFirefoxVaApiSystemFixes(rootfs)

        val helper = File(rootfs, "usr/local/bin/alw-wrap-firefox-gfxtest")
        assertTrue("helper must exist", helper.isFile)
        assertTrue("helper must be executable", helper.canExecute())
        assertTrue(
            "pacman hook must exist",
            File(rootfs, "etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook").isFile
        )
        assertTrue(
            "autoconfig vendor pointer must exist",
            File(rootfs, "usr/lib/firefox/defaults/pref/alw-autoconfig.js").isFile
        )
        val cfg = File(rootfs, "usr/lib/firefox/alw-vaapi.cfg")
        assertTrue("vaapi cfg must exist", cfg.isFile)
        assertTrue(cfg.readText().startsWith("// ALW system-wide VA-API defaults"))
    }

    @Test
    fun testSessionEnsureWrapsPristineGfxtestElfImmediatelyAndIdempotently() {
        // Firefox already installed: the session-ensure pass must wrap the
        // pristine ELF right away (no waiting for the next pacman
        // transaction), and re-running must leave the wrapper untouched.
        val rootfs = tempFolder.newFolder("rootfs_wrap")
        val elf = byteArrayOf(0x7F, 'E'.code.toByte(), 'L'.code.toByte(), 'F'.code.toByte(), 2, 1)
        File(rootfs, "usr/lib/firefox/gfxtest").apply {
            parentFile?.mkdirs()
            writeBytes(elf)
        }

        RiceShimGenerator.installFirefoxVaApiSystemFixes(rootfs)

        val real = File(rootfs, "usr/lib/firefox/gfxtest.real")
        assertTrue("pristine ELF must be moved to gfxtest.real", real.isFile)
        assertTrue(real.readBytes().contentEquals(elf))
        val gfxtest = File(rootfs, "usr/lib/firefox/gfxtest")
        assertTrue(
            "gfxtest must now be the wrapper script",
            gfxtest.readText().startsWith("#!/usr/bin/bash")
        )
        assertTrue(gfxtest.readText().contains("MESA_ACCELERATED"))
        assertTrue("wrapper must be executable", gfxtest.canExecute())

        // Second pass: gfxtest is the wrapper (not ELF) -> never re-wrapped.
        RiceShimGenerator.installFirefoxVaApiSystemFixes(rootfs)
        assertTrue(gfxtest.readText().startsWith("#!/usr/bin/bash"))
        assertTrue(real.readBytes().contentEquals(elf))
    }

    @Test
    fun testSessionEnsureNeverTouchesForeignGfxtestScript() {
        // A non-ELF gfxtest (e.g. a foreign shell script) must never be moved.
        val rootfs = tempFolder.newFolder("rootfs_foreign")
        val gfxtest = File(rootfs, "usr/lib/firefox/gfxtest").apply {
            parentFile?.mkdirs()
            writeText("#!/bin/sh\necho foreign\n")
        }

        RiceShimGenerator.installFirefoxVaApiSystemFixes(rootfs)

        assertTrue(gfxtest.readText().contains("foreign"))
        assertFalse(File(rootfs, "usr/lib/firefox/gfxtest.real").exists())
    }
}
