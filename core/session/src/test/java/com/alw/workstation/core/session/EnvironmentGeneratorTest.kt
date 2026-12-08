package com.alw.workstation.core.session

import com.alw.workstation.core.session.model.StackProfile
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class EnvironmentGeneratorTest {

    /** The shipped default is freedreno, so Turnip-specific coverage opts in explicitly. */
    private fun turnipProfile(): StackProfile {
        val base = StackProfile.defaultArchXiaomiPad8()
        return base.copy(
            gpu = base.gpu.copy(
                driverMode = StackProfile.DriverMode.TURNIP_KGSL,
                mesaLoaderOverride = "zink"
            )
        )
    }

    @Test
    fun testUtf8LocaleForTerminalsAndQt() {
        // Android sets no LANG/LC_*, so guest glibc defaults to POSIX "C"
        // (ANSI_X3.4-1968). foot refuses to start and Quickshell warns on every
        // QML load without a UTF-8 locale; C.UTF-8 is the only one in this rootfs.
        val env = EnvironmentGenerator.generateEnvironment(
            turnipProfile(), File("/tmp/runtime-0")
        )
        assertEquals("C.UTF-8", env["LANG"])
        assertEquals("C.UTF-8", env["LC_ALL"])
    }

    @Test
    fun testTurnipKgslEnvironment() {
        val profile = turnipProfile()
        val runtimeDir = File("/tmp/runtime-0")
        val env = EnvironmentGenerator.generateEnvironment(profile, runtimeDir)

        assertEquals("wayland-0", env["WAYLAND_DISPLAY"])
        assertEquals("/tmp/rt", env["XDG_RUNTIME_DIR"])
        assertEquals("Hyprland", env["XDG_CURRENT_DESKTOP"])
        assertEquals("wayland", env["AQ_BACKEND"])
        assertEquals("wayland", env["WLR_BACKENDS"])
        assertEquals("gles2", env["WLR_RENDERER"])
        assertEquals("wayland", env["ELECTRON_OZONE_PLATFORM_HINT"])
        assertEquals("1", env["MOZ_ENABLE_WAYLAND"])
        assertEquals("wayland", env["QT_QPA_PLATFORM"])
        assertEquals("0", env["UV_USE_IO_URING"])
        assertEquals("1", env["APPIMAGE_EXTRACT_AND_RUN"])

        // Build cache redirection
        assertEquals("/home/alw/.cache/cargo-target", env["CARGO_TARGET_DIR"])
        assertEquals("/home/alw/.cache/uv-env", env["UV_PROJECT_ENVIRONMENT"])
        assertEquals("/home/alw/.cache/pnpm-store", env["PNPM_STORE_DIR"])
        assertEquals("/home/alw/.cache/go-build", env["GOCACHE"])

        // Turnip ICD exported for the whole session (verified on-device: Adreno 825)
        assertEquals("/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json", env["VK_ICD_FILENAMES"])
        assertEquals("/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json", env["VK_DRIVER_FILES"])
        assertEquals("noconform", env["TU_DEBUG"])
        assertEquals("immediate", env["MESA_VK_WSI_PRESENT_MODE"])
        assertEquals("0", env["LIBGL_ALWAYS_SOFTWARE"])
        // The compositor keeps kms_swrast: zink fails GBM EGL init on the virtual node.
        // Applications get Turnip+Zink from the alw-gui-run shim instead.
        assertEquals("kms_swrast", env["MESA_LOADER_DRIVER_OVERRIDE"])
        assertNull(env["GALLIUM_DRIVER"])
        assertEquals("0", env["ALW_COMPOSITOR_ZINK"])

        // Hyprland nested-backend requirements (no logind/seatd, no DRM cursor plane)
        assertEquals("noop", env["LIBSEAT_BACKEND"])
        assertEquals("1", env["WLR_NO_HARDWARE_CURSORS"])

        // Audio bridge variables
        assertEquals("unix:/run/user/1000/pulse/native", env["PULSE_SERVER"])
        assertEquals("/tmp/rt", env["PIPEWIRE_RUNTIME_DIR"])
    }

    @Test
    fun testForceCompositorZinkSwitchesTheCompositorLoader() {
        val base = turnipProfile()
        val profile = base.copy(gpu = base.gpu.copy(forceCompositorZink = true))
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-1"))

        // Research toggle: the compositor itself moves to Turnip+Zink.
        assertEquals("zink", env["MESA_LOADER_DRIVER_OVERRIDE"])
        assertEquals("zink", env["GALLIUM_DRIVER"])
        assertEquals("0", env["LIBGL_ALWAYS_SOFTWARE"])
        assertEquals("1", env["ALW_COMPOSITOR_ZINK"])
    }

    @Test
    fun testFreedrenoKgslKeepsLoaderAndCompositorOnKgsl() {
        val base = StackProfile.defaultArchXiaomiPad8()
        val profile = base.copy(
            gpu = base.gpu.copy(
                driverMode = StackProfile.DriverMode.FREEDRENO_KGSL,
                // A leftover "zink" override from a persisted profile must not win.
                mesaLoaderOverride = "zink"
            )
        )
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-fd"))

        // Direct GL/GLES on KGSL: no Vulkan layer between the app and the Adreno.
        assertEquals("kgsl", env["MESA_LOADER_DRIVER_OVERRIDE"])
        assertEquals("kgsl", env["GALLIUM_DRIVER"])
        assertEquals("0", env["LIBGL_ALWAYS_SOFTWARE"])
        // Tiled/UBWC frames shear through the bridge's linear dma-buf upload.
        assertEquals("sysmem,noubwc", env["FD_MESA_DEBUG"])
        assertEquals("gles2", env["WLR_RENDERER"])
        // Vulkan applications keep the Turnip ICD.
        assertEquals("/opt/drivers/turnip/active/freedreno_icd.aarch64.json", env["VK_ICD_FILENAMES"])
        // The compositor is not demoted to kms_swrast in this mode.
        assertNull(env["ALW_COMPOSITOR_ZINK"])
    }

    @Test
    fun testAdrenoProprietaryZinkEnvironment() {
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            gpu = StackProfile.defaultArchXiaomiPad8().gpu.copy(
                driverMode = StackProfile.DriverMode.ADRENO_PROPRIETARY_ZINK,
                mesaLoaderOverride = "zink"
            )
        )
        val runtimeDir = File("/tmp/runtime-0")
        val env = EnvironmentGenerator.generateEnvironment(profile, runtimeDir)

        assertEquals("/opt/drivers/turnip/active/adreno_icd.aarch64.json", env["VK_ICD_FILENAMES"])
        assertEquals("/opt/drivers/turnip/active/adreno_icd.aarch64.json", env["VK_DRIVER_FILES"])
        // Hyprland compositor is pinned to the virtual node's kms_swrast GBM path
        assertEquals("kms_swrast", env["MESA_LOADER_DRIVER_OVERRIDE"])
        assertNull(env["GALLIUM_DRIVER"])
    }

    @Test
    fun testNonHyprlandCompositorKeepsZinkDriver() {
        // KWin/Plasma profiles keep the Turnip/Zink driver selection (no compositor split)
        val base = turnipProfile()
        val profile = base.copy(
            compositor = base.compositor.copy(
                type = StackProfile.CompositorType.PLASMA,
                execCommand = "startplasma-wayland"
            )
        )
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-plasma"))

        assertEquals("zink", env["MESA_LOADER_DRIVER_OVERRIDE"])
        assertEquals("zink", env["GALLIUM_DRIVER"])
    }

    @Test
    fun testSafeModeLlvmpipeEnvironment() {
        val profile = StackProfile.safeModeProfile()
        val runtimeDir = File("/tmp/runtime-0")
        val env = EnvironmentGenerator.generateEnvironment(profile, runtimeDir)

        assertEquals("LabWC", env["XDG_CURRENT_DESKTOP"])
        assertEquals("llvmpipe", env["MESA_LOADER_DRIVER_OVERRIDE"])
        assertEquals("llvmpipe", env["GALLIUM_DRIVER"])
        assertEquals("1", env["LIBGL_ALWAYS_SOFTWARE"])
        assertNull(env["VK_ICD_FILENAMES"])
        assertNull(env["VK_DRIVER_FILES"])
    }

    @Test
    fun testFexEmulationEnvironment() {
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            emulation = StackProfile.EmulationConfig(
                enabled = true,
                engine = StackProfile.EmulationEngine.FEX,
                thunkLibsEnabled = true
            )
        )
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-fex"))

        assertEquals("/opt/overlays/fex/active/thunks/host", env["FEX_THUNKHOSTPATH"])
        assertEquals("/opt/overlays/fex/active/thunks/guest", env["FEX_THUNKGUESTPATH"])
        assertEquals("/opt/overlays/fex/active/rootfs", env["FEX_ROOTFS"])
    }

    @Test
    fun testFexEmulationWithoutThunks() {
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            emulation = StackProfile.EmulationConfig(
                enabled = true,
                engine = StackProfile.EmulationEngine.FEX,
                thunkLibsEnabled = false
            )
        )
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-fex-nothunk"))

        assertNull(env["FEX_THUNKHOSTPATH"])
        assertNull(env["FEX_THUNKGUESTPATH"])
        assertNull(env["FEX_ROOTFS"])
    }

    @Test
    fun testBox64EmulationEnvironment() {
        val profile = StackProfile.defaultArchXiaomiPad8().copy(
            emulation = StackProfile.EmulationConfig(
                enabled = true,
                engine = StackProfile.EmulationEngine.BOX64
            )
        )
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-box"))

        assertEquals("/opt/overlays/box64/active/lib:/opt/drivers/turnip/active/lib", env["BOX64_LD_LIBRARY_PATH"])
        assertEquals("/opt/overlays/box64/active/bin", env["BOX64_PATH"])
        assertEquals("1", env["BOX64_LOG"])
        assertEquals("1", env["BOX64_NOBANNER"])
    }

    @Test
    fun testLdFastFreedrenoUsesPackagedIcdInsteadOfTurnipStore() {
        // TASK-054: /opt/drivers/turnip/active is bind-mounted only on the PROOT
        // path; under LD_FAST the rootfs directory is empty (verified on-device
        // 2026-12-08), so the dangling /opt ICD declaration must be replaced
        // with the rootfs-packaged freedreno ICD (present alongside
        // /usr/lib/libvulkan_freedreno.so).
        val base = StackProfile.defaultArchXiaomiPad8()
        val profile = base.copy(executionBackend = StackProfile.ExecutionBackend.LD_FAST)
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-icd-ldfast"))

        assertEquals("/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json", env["VK_ICD_FILENAMES"])
        assertEquals("/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json", env["VK_DRIVER_FILES"])
    }

    @Test
    fun testProotFreedrenoKeepsTurnipStoreIcd() {
        // The PROOT path bind-mounts the shared driver store: the /opt ICD
        // declaration stays (zero regression on the shipped default backend).
        val env = EnvironmentGenerator.generateEnvironment(
            StackProfile.defaultArchXiaomiPad8(), File("/tmp/runtime-icd-proot")
        )
        assertEquals("/opt/drivers/turnip/active/freedreno_icd.aarch64.json", env["VK_ICD_FILENAMES"])
        assertEquals("/opt/drivers/turnip/active/freedreno_icd.aarch64.json", env["VK_DRIVER_FILES"])
    }

    @Test
    fun testTermuxVaCodecBridgeEnvForLdFastKgsl() {
        // TASK-048: LD_FAST + FREEDRENO_KGSL sessions export the termux-va
        // variables so the guest Mesa tva megadriver reaches the host daemon.
        val base = StackProfile.defaultArchXiaomiPad8()
        val profile = base.copy(
            executionBackend = StackProfile.ExecutionBackend.LD_FAST
        )
        val env = EnvironmentGenerator.generateEnvironment(profile, File("/tmp/runtime-tva"))

        assertEquals("termuxva", env["LIBVA_DRIVER_NAME"])
        assertEquals("1", env["TERMUX_VA_BRIDGE"])
        assertEquals("kgsl", env["TERMUX_VA_GPU_BACKEND"])
        assertEquals("/tmp/termux-va/termux-va.sock", env["TERMUX_VA_SOCKET"])
        // TASK-048: browser DRM path pinned to the Adreno KGSL node.
        assertEquals("/dev/kgsl-3d0", env["MOZ_DRM_DEVICE"])
    }

    @Test
    fun testTermuxVaEnvAbsentForProotBackend() {
        // The codec bridge is LD_FAST-only; the default PROOT profile must not
        // carry the termux-va variables (zero regression on the shipped default).
        val env = EnvironmentGenerator.generateEnvironment(
            StackProfile.defaultArchXiaomiPad8(), File("/tmp/runtime-proot")
        )
        assertNull(env["LIBVA_DRIVER_NAME"])
        assertNull(env["TERMUX_VA_BRIDGE"])
        assertNull(env["TERMUX_VA_GPU_BACKEND"])
        assertNull(env["TERMUX_VA_SOCKET"])
        assertNull(env["MOZ_DRM_DEVICE"])
    }
}
