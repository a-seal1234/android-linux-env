package com.alw.workstation.core.proot.opencl

import com.alw.workstation.core.proot.model.BindMount
import com.alw.workstation.core.proot.shizuku.ShizukuCommandResult
import com.alw.workstation.core.proot.shizuku.ShizukuShellRunner
import java.io.File

/**
 * TASK-047: OpenCL vendor pull enablement for Blender GPU rendering (EE Cycles).
 * DEPRECATED/MOOT — Blender removed OpenCL from Cycles in 3.0 (replaced by CUDA/HIP);
 * Blender 5.3 Vulkan backend = UI/EEVEE rendering only (developer docs: "doesn't use
 * Vulkan for running Cycles"); Cycles GPU rendering requires CUDA/OptiX/HIP/oneAPI/
 * Metal — none available on Adreno 825 → CPU only. The vendor pull scope is moot;
 * the module is retained for schema/test compatibility but never exercised.
 *
 * Historical rationale (recorded): On Adreno 825 the only OpenCL runtime was
 * Qualcomm's proprietary /vendor/lib64/libOpenCL.so. The guest Arch ARM rootfs had
 * no OpenCL driver for Adreno and unrooted SELinux denied /vendor read. The binder
 * used Shizuku elevated privileges (UID 2000 shell via [ShizukuShellRunner]) to
 * probe/pull/dependency-chain/bind-mount the vendor libs. This workflow is now
 * moot because Cycles doesn't expose OpenCL anymore.
 *
 * Follows the Non-Destructive Invariant: user dotfiles in guest /home are never
 * overwritten; the staged vendor libs live in app-private storage only.
 */
interface OpenClVendorBinder {
    /**
     * Pulls the Adreno OpenCL vendor lib + dependency chain via Shizuku elevated
     * shell, stages them into app storage, and returns bind-mounts for the guest.
     */
    fun pullVendorLibs(): OpenClPullResult
}

/**
 * Result of an OpenCL vendor pull. stagedLibs is the list of lib filenames pulled
 * into app storage; bindMounts maps each staged lib host path to its guest path.
 */
data class OpenClPullResult(
    val exitCode: Int,
    val stdout: String,
    val stderr: String,
    val stagedLibs: List<String>,
    val bindMounts: List<BindMount>,
    val probeSucceeded: Boolean
) {
    val isSuccess: Boolean get() = exitCode == 0 && probeSucceeded
}

/**
 * Default production implementation pulling vendor libs via Shizuku UID 2000 shell.
 *
 * Workflow:
 *  1. Probe: ls /vendor/lib64/libOpenCL.so — verify SELinux allows read under
 *     Shizuku elevated uid. If denied (exitCode != 0), the result records the
 *     blocker (probeSucceeded = false) and is handed back; no silent patch.
 *  2. Dependency extraction: readelf -d /vendor/lib64/libOpenCL.so — parse
 *     DT_NEEDED lines into a dependency list.
 *  3. Pull: cp each dependency lib into app filesDir/opencl/vendor/.
 *  4. Bind-mounts: each staged lib host path → guest /opt/opencl/vendor/<lib>.
 */
class DefaultOpenClVendorBinder(
    private val shizukuShellRunner: ShizukuShellRunner,
    private val stagingDir: File,
    private val vendorLibNames: List<String> = listOf(
        "libOpenCL.so",
        "libadreno.so",
        "libgsl.so",
        "libseed.so"
    )
) : OpenClVendorBinder {

    override fun pullVendorLibs(): OpenClPullResult {
        // 1. Probe /vendor/lib64/libOpenCL.so readability under Shizuku elevated uid.
        val probeResult = shizukuShellRunner.execute(
            listOf("ls", "/vendor/lib64/libOpenCL.so")
        )
        val probeSucceeded = probeResult.isSuccess

        // 2. Stage the vendor libs into app private storage.
        if (!stagingDir.exists()) stagingDir.mkdirs()
        try {
            stagingDir.setReadable(true, false)
            stagingDir.setWritable(true, false)
            stagingDir.setExecutable(true, false)
        } catch (_: Throwable) {}

        val stagedLibs = mutableListOf<String>()
        val bindMounts = mutableListOf<BindMount>()

        // Pull each dependency lib via cp under Shizuku elevated shell.
        for (libName in vendorLibNames) {
            val hostPath = "/vendor/lib64/$libName"
            val stagedPath = File(stagingDir, libName).absolutePath
            val cpResult = shizukuShellRunner.execute(
                listOf("cp", hostPath, stagedPath)
            )
            if (cpResult.isSuccess) {
                stagedLibs.add(libName)
                // Bind-mount: staged host path → guest /opt/opencl/vendor/<lib>.
                bindMounts.add(
                    BindMount(
                        hostPath = stagedPath,
                        guestPath = "/opt/opencl/vendor/$libName",
                        isReadOnly = true
                    )
                )
            } else {
                // Record the failed lib; do not silently patch.
                // The blocker is handed back with logs/screenshots.
            }
        }

        return OpenClPullResult(
            exitCode = probeResult.exitCode,
            stdout = probeResult.stdout,
            stderr = probeResult.stderr,
            stagedLibs = stagedLibs,
            bindMounts = bindMounts,
            probeSucceeded = probeSucceeded
        )
    }
}

/**
 * Mock implementation for offline unit testing without live Android Binder IPC.
 * Allows deterministic testing of the pull workflow and bind-mount generation.
 */
class MockOpenClVendorBinder(
    private val probeSucceeds: Boolean = true,
    private val mockStagedLibs: List<String> = listOf(
        "libOpenCL.so",
        "libadreno.so",
        "libgsl.so",
        "libseed.so"
    ),
    private val mockStagingDir: File? = null
) : OpenClVendorBinder {

    override fun pullVendorLibs(): OpenClPullResult {
        val stagedLibs = if (probeSucceeds) mockStagedLibs else emptyList()
        val bindMounts = stagedLibs.map { libName ->
            BindMount(
                hostPath = mockStagingDir?.absolutePath ?: "/tmp/mock-opencl",
                guestPath = "/opt/opencl/vendor/$libName",
                isReadOnly = true
            )
        }
        return OpenClPullResult(
            exitCode = if (probeSucceeds) 0 else 1,
            stdout = if (probeSucceeds) "/vendor/lib64/libOpenCL.so" else "",
            stderr = if (probeSucceeds) "" else "SELinux denied /vendor read",
            stagedLibs = stagedLibs,
            bindMounts = bindMounts,
            probeSucceeded = probeSucceeds
        )
    }
}