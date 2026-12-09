package com.alw.workstation.core.proot.provisioning

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ArchProvisioningScriptBuilderTest {

    @Test
    fun testDefaultScriptContainsAllSteps() {
        val config = ProvisioningConfig(
            defaultUser = "developer",
            shell = "/bin/zsh"
        )
        val script = ArchProvisioningScriptBuilder.buildScript(config)

        // Boilerplate
        assertTrue(script.startsWith("#!/bin/bash\nset -eo pipefail"))

        // DNS & Pacman 7 Sandbox configuration
        assertTrue(script.contains("nameserver 1.1.1.1"))
        assertTrue(script.contains("DisableSandbox"))

        // Step 1: Pacman keyrings
        assertTrue(script.contains("pacman-key --init"))
        assertTrue(script.contains("pacman-key --populate archlinuxarm"))

        // Step 2: System sync and package ignores
        assertTrue(script.contains("IgnorePkg = linux-aarch64 linux-firmware mkinitcpio"))
        assertTrue(script.contains("pacman -Syyu --noconfirm"))

        // Step 3: Core packages
        assertTrue(script.contains("pacman -S --noconfirm --needed"))
        assertTrue(script.contains("xorg-xwayland"))
        assertTrue(script.contains("pipewire"))
        assertTrue(script.contains("wireplumber"))
        assertTrue(script.contains("hyprland"))
        assertTrue(script.contains("labwc"))
        assertTrue(script.contains("kitty"))
        assertTrue(script.contains("base-devel"))
        assertTrue(script.contains("fastfetch"))
        assertTrue(script.contains("quickshell"))
        assertTrue(script.contains("wtype"))
        assertTrue(script.contains("/etc/alw/ld_fast/libc.so.6"))

        // Step 4: User creation & sudoers
        assertTrue(script.contains("useradd -m -s \"/bin/zsh\" -G wheel \"developer\""))
        assertTrue(script.contains("%wheel ALL=(ALL:ALL) NOPASSWD: ALL"))
        assertTrue(script.contains("00-wheel-nopasswd"))

        // Step 5: AUR makepkg wrapper
        assertTrue(script.contains("/usr/local/bin/makepkg-wrapper"))
        assertTrue(script.contains("exec /usr/bin/makepkg --mflags \"-A\" \"\$@\""))

        // Step 6: Global Wayland and Electron sandbox flags
        assertTrue(script.contains("ELECTRON_OZONE_PLATFORM_HINT=wayland"))
        assertTrue(script.contains("MOZ_ENABLE_WAYLAND=1"))
        assertTrue(script.contains("QT_QPA_PLATFORM=wayland"))
        assertTrue(script.contains("/etc/chromium-flags.conf"))
        assertTrue(script.contains("--no-sandbox"))
        assertTrue(script.contains("--disable-gpu-sandbox"))

        // Step 7: Low-latency PulseAudio / PipeWire audio bridge
        assertTrue(script.contains("/etc/pulse/client.conf"))
        assertTrue(script.contains("default-server = unix:/tmp/rt/pulse/native"))
        assertTrue(script.contains("enable-shm = false"))
        assertTrue(script.contains("ln -sfn /tmp/rt/pulse /run/user/1000/pulse"))
        assertTrue(script.contains("PULSE_SERVER=unix:/run/user/1000/pulse/native unix:/tmp/rt/pulse/native"))
        assertTrue(script.contains("PIPEWIRE_RUNTIME_DIR=/tmp/rt"))

        // Step 8: Android PTY & Pacman root access compatibility shim
        assertTrue(script.contains("==> Step 8/8: Materializing Android PTY & Pacman access shim..."))
        assertTrue(script.contains("/usr/lib/libalw_shim.so"))
        assertTrue(script.contains("/etc/ld.so.preload"))
        assertTrue(script.contains("ttyname_r"))
        assertTrue(script.contains("libalw_shim.so"))
    }

    @Test
    fun testDmaHeapAhbHookWidenedBeyondFullFrameWindow() {
        // TASK-049: the generated guest shim must divert every DMA_HEAP
        // allocation >= 512 KiB to the host AHardwareBuffer pool (zero-copy
        // presentation). The dma-heap `len` field is a raw byte size, so the
        // shim encodes it as (lo32, hi32) and always uses the host flags=1
        // "full-surface expansion" mode (panel-width, size-covering buffer);
        // the host enforces the tight stride and rejects what it cannot
        // represent, so the shim only accepts size-covering responses.
        val config = ProvisioningConfig(
            defaultUser = "developer",
            shell = "/bin/bash"
        )
        val script = ArchProvisioningScriptBuilder.buildScript(config)

        assertTrue(script.contains("ha->len >= 0x80000ULL"))
        assertTrue(script.contains("(uint32_t)(ha->len & 0xffffffffULL)"))
        assertTrue(script.contains("(uint32_t)(ha->len >> 32), 32, 1, &pitch, &sz"))
        assertTrue(script.contains("ahbFd >= 0 && sz >= ha->len"))
        // The old broken packed-w/h decode (len is a byte size, not w/h)
        // and the narrow 24-36 MB flags split must be gone.
        assertFalse(script.contains("ahbFlags = (ha->len >= 0x1800000ULL && ha->len <= 0x2400000ULL) ? 1 : 0"))
        assertFalse(script.contains("if (ahbW > 0 && ahbH > 0 && ha->len >= 0x80000ULL) {"))
    }

    @Test
    fun testAbsoluteDtNeededNormalizerWired() {
        // TASK-050 AC-03: the generated provisioning script must materialize
        // the absolute-DT_NEEDED normalizer (guest Python script + pacman
        // PostTransaction hook) BEFORE the first pacman transaction, and run
        // a one-shot normalization pass at the end for base-tarball packages.
        val config = ProvisioningConfig(
            defaultUser = "developer",
            shell = "/bin/bash"
        )
        val script = ArchProvisioningScriptBuilder.buildScript(config)

        // The embedded normalizer script resource is present and non-trivial.
        val normalizer = ArchProvisioningScriptBuilder.fixDtNeededScript()
        assertTrue(normalizer.isNotEmpty())
        assertTrue(normalizer.contains("DT_NEEDED"))
        assertTrue(normalizer.contains("ALW_ABSOLUTE_DT_NEEDED"))

        // Guest-side materialization targets.
        assertTrue(script.contains("/etc/alw/fix-dt-needed.py"))
        assertTrue(script.contains("/etc/pacman.d/hooks/99-alw-fix-dt-needed.hook"))
        assertTrue(script.contains("When = PostTransaction"))
        assertTrue(script.contains("Exec = /usr/bin/python3 /etc/alw/fix-dt-needed.py"))

        // The hook + script must be written before the first pacman transaction
        // (system sync), so every install/upgrade fires the hook.
        val hookIdx = script.indexOf("99-alw-fix-dt-needed.hook")
        val syncIdx = script.indexOf("pacman -Syyu --noconfirm")
        assertTrue(hookIdx in 0 until syncIdx)

        // A one-shot pass runs at the very end (after Mesa staging) and is
        // guarded so a missing python3 never breaks provisioning.
        assertTrue(script.contains("python3 /etc/alw/fix-dt-needed.py || echo 'DT_NEEDED normalization warning, continuing'"))
        val oneShotIdx = script.indexOf("one-shot absolute DT_NEEDED normalization pass")
        val completeIdx = script.indexOf("Provisioning complete!")
        assertTrue(oneShotIdx in 0 until completeIdx)
    }

    @Test
    fun testFirefoxVaApiSystemFixWired() {
        // TASK-054 round 7: the provisioning script must materialize the
        // system-wide Firefox VA-API fix (gfxtest wrapper installer + pacman
        // PostTransaction hook + AutoConfig vendor prefs) BEFORE the first
        // pacman transaction, and run the installer once at the end for a
        // pre-installed Firefox.
        val config = ProvisioningConfig(
            defaultUser = "developer",
            shell = "/bin/bash"
        )
        val script = ArchProvisioningScriptBuilder.buildScript(config)

        // Materialization targets.
        assertTrue(script.contains("/usr/local/bin/alw-wrap-firefox-gfxtest"))
        assertTrue(script.contains("/etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook"))
        assertTrue(script.contains("/usr/lib/firefox/defaults/pref/alw-autoconfig.js"))
        assertTrue(script.contains("/usr/lib/firefox/alw-vaapi.cfg"))

        // Hook fires on every Firefox install/upgrade.
        assertTrue(script.contains("Type = Package"))
        assertTrue(script.contains("Target = firefox"))
        assertTrue(script.contains("Operation = Install"))
        assertTrue(script.contains("Operation = Upgrade"))
        assertTrue(script.contains("When = PostTransaction"))
        assertTrue(script.contains("Exec = /usr/local/bin/alw-wrap-firefox-gfxtest"))

        // AutoConfig payload: vendor pointer + the 6 system-wide defaults.
        assertTrue(script.contains("pref(\"general.config.filename\", \"alw-vaapi.cfg\")"))
        assertTrue(script.contains("pref(\"general.config.obscure_value\", 0)"))
        assertTrue(script.contains("// ALW system-wide VA-API defaults"))
        assertTrue(script.contains("defaultPref(\"media.hardware-video-decoding.force-enabled\", true)"))
        assertTrue(script.contains("defaultPref(\"media.ffmpeg.vaapi.enabled\", true)"))
        assertTrue(script.contains("defaultPref(\"widget.dmabuf.force-enabled\", true)"))
        assertTrue(script.contains("defaultPref(\"gfx.webrender.all\", true)"))
        assertTrue(script.contains("defaultPref(\"layers.acceleration.force-enabled\", true)"))
        assertTrue(script.contains("defaultPref(\"security.sandbox.gpu.level\", 0)"))

        // Wrapper installer payload (device-verified patch logic).
        assertTrue(script.contains("MESA_ACCELERATED"))
        assertTrue(script.contains("DRM_RENDERDEVICE"))
        assertTrue(script.contains("/dev/kgsl-3d0"))

        // Written before the first pacman transaction (system sync).
        val helperIdx = script.indexOf("/usr/local/bin/alw-wrap-firefox-gfxtest")
        val syncIdx = script.indexOf("pacman -Syyu --noconfirm")
        assertTrue(helperIdx in 0 until syncIdx)

        // One-shot immediate pass near the end (guarded, before completion).
        assertTrue(
            script.contains(
                "/usr/local/bin/alw-wrap-firefox-gfxtest || echo 'ALW gfxtest wrap warning, continuing'"
            )
        )
        val wrapIdx = script.indexOf("one-shot Firefox gfxtest wrap pass")
        val completeIdx = script.indexOf("Provisioning complete!")
        assertTrue(wrapIdx in 0 until completeIdx)
    }

    @Test
    fun testAdditionalPackagesIncluded() {
        val config = ProvisioningConfig(
            additionalPackages = listOf("tmux", "htop", "rust")
        )
        val script = ArchProvisioningScriptBuilder.buildScript(config)

        assertTrue(script.contains("tmux"))
        assertTrue(script.contains("htop"))
        assertTrue(script.contains("rust"))
    }

    @Test
    fun testSkippedOptions() {
        val config = ProvisioningConfig(
            configurePacmanKeys = false,
            ignoreKernelPackages = false,
            updateSystem = false,
            installCorePackages = false,
            installAurWrapper = false,
            configureWaylandFlags = false,
            configureChromiumSandboxFlags = false,
            configureAudioBridge = false
        )
        val script = ArchProvisioningScriptBuilder.buildScript(config)

        assertFalse(script.contains("pacman-key --init"))
        assertFalse(script.contains("IgnorePkg = linux-aarch64"))
        assertFalse(script.contains("pacman -Syu"))
        assertFalse(script.contains("pacman -S --noconfirm --needed"))
        assertFalse(script.contains("makepkg --mflags"))
        assertFalse(script.contains("ELECTRON_OZONE_PLATFORM_HINT=wayland"))
        assertFalse(script.contains("/etc/chromium-flags.conf"))
        assertFalse(script.contains("/etc/pulse/client.conf"))
        assertFalse(script.contains("enable-shm = false"))
    }
}
