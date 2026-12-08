package com.alw.workstation.core.proot.fakefs

import android.os.SystemClock
import com.alw.workstation.core.proot.RuntimeDirectories
import com.alw.workstation.core.proot.model.BindMount
import java.io.File
import java.io.FileInputStream

/**
 * Manages the host-backed Virtual Fake Filesystem layer for unrooted PRoot execution.
 *
 * Responsibilities:
 * 1. Materializes writable host-backed directories:
 *    - `dev/shm`, `tmp`, `var/tmp`, `run`, `run/lock`, `run/dbus`, `run/user/1000`
 * 2. Materializes standard network configuration files:
 *    - `etc/resolv.conf`, `etc/hosts`
 * 3. Generates synthetic proc nodes:
 *    - `proc/stat`, `proc/uptime`, `proc/loadavg`, `proc/version`
 *    and binds them ONLY when the corresponding host proc node is unreadable
 *    due to Android 16 SELinux restrictions.
 */
class FakeFsManager(
    val baseDir: File,
    private val hostProcChecker: (String) -> Boolean = defaultHostProcChecker,
    private val dnsServersProvider: () -> List<String> = { emptyList() }
) {
    companion object {
        val defaultHostProcChecker: (String) -> Boolean = { path ->
            val file = File(path)
            if (!file.exists()) {
                false
            } else {
                try {
                    FileInputStream(file).use { it.read() }
                    true
                } catch (_: Throwable) {
                    false
                }
            }
        }
    }

    constructor(
        dirs: RuntimeDirectories,
        hostProcChecker: (String) -> Boolean = defaultHostProcChecker,
        dnsServersProvider: () -> List<String> = { emptyList() }
    ) : this(dirs.fakefsBaseDir, hostProcChecker, dnsServersProvider)

    val devShmDir: File get() = File(baseDir, "dev/shm")
    val devDriDir: File get() = File(baseDir, "dev/dri")
    val tmpDir: File get() = File(baseDir, "tmp")
    val varTmpDir: File get() = File(baseDir, "var/tmp")
    val runDir: File get() = File(baseDir, "run")
    val runLockDir: File get() = File(runDir, "lock")
    val runDbusDir: File get() = File(runDir, "dbus")
    val runUser1000Dir: File get() = File(runDir, "user/1000")

    val etcResolvConf: File get() = File(baseDir, "etc/resolv.conf")
    val etcHosts: File get() = File(baseDir, "etc/hosts")

    val procStat: File get() = File(baseDir, "proc/stat")
    val procUptime: File get() = File(baseDir, "proc/uptime")
    val procLoadavg: File get() = File(baseDir, "proc/loadavg")
    val procVersion: File get() = File(baseDir, "proc/version")

    // TASK-054: PCI-less SoC — staged /proc/bus/pci overlay. The host
    // /proc/bus/pci/devices node is root-owned (EACCES in the app domain),
    // which aborts Firefox's gfxtest get_pci_status pre-check before any
    // EGL probe (FEATURE_FAILURE_GLXTEST_FAILED -> gfxVars blocklists HW
    // decode). Staged as an empty world-readable file (0444) and bound over
    // /proc/bus/pci only when the host node is unreadable; the LD_FAST
    // counterpart is the /proc/bus/pci MOUNT_REWRITE in vfs_core.c.
    val procBusPciDir: File get() = File(baseDir, "proc/bus/pci")
    val procBusPciDevices: File get() = File(procBusPciDir, "devices")

    // TASK-025: fake sysfs trees consumed by rice battery/backlight modules.
    val sysPowerSupplyDir: File get() = File(baseDir, "sys/class/power_supply/BAT0")
    val sysBacklightDir: File get() = File(baseDir, "sys/class/backlight/alw_backlight")

    /**
     * Materializes all fake filesystem directories and files on host storage.
     */
    fun materialize(): FakeFsManager {
        // Materialize writable host-backed directories
        listOf(
            devShmDir,
            devDriDir,
            tmpDir,
            varTmpDir,
            runDir,
            runLockDir,
            runDbusDir,
            runUser1000Dir
        ).forEach { dir ->
            if (!dir.exists()) {
                dir.mkdirs()
            }
            try {
                dir.setReadable(true, false)
                dir.setWritable(true, false)
                dir.setExecutable(true, false)
            } catch (_: Throwable) {}
        }

        // Subdirectories required inside tmp
        val runtimeAlwDir = File(tmpDir, "rt")

        // Virtual DRI directory: listable /dev/dri with a renderD128 placeholder entry
        // (the real node is SELinux-denied; ProotRunner binds the DMA-BUF heap over the
        // file path and the android_dri PRoot extension spoofs its char-device stat).
        val driRenderNode = File(devDriDir, "renderD128")
        if (!driRenderNode.exists()) {
            driRenderNode.writeText("")
        }

        if (!runtimeAlwDir.exists()) {
            runtimeAlwDir.mkdirs()
            try {
                runtimeAlwDir.setReadable(true, false)
                runtimeAlwDir.setWritable(true, false)
                runtimeAlwDir.setExecutable(true, false)
            } catch (_: Throwable) {}
        }

        // Bridge sockets into run/user/1000
        val runUser1000Pulse = File(runUser1000Dir, "pulse")
        if (!runUser1000Pulse.exists()) {
            try {
                java.nio.file.Files.createSymbolicLink(
                    runUser1000Pulse.toPath(),
                    java.nio.file.Paths.get("/tmp/rt/pulse")
                )
            } catch (_: Throwable) {}
        }
        val runUser1000W0 = File(runUser1000Dir, "wayland-0")
        if (!runUser1000W0.exists()) {
            try {
                java.nio.file.Files.createSymbolicLink(
                    runUser1000W0.toPath(),
                    java.nio.file.Paths.get("/tmp/rt/wayland-0")
                )
            } catch (_: Throwable) {}
        }
        val runUser1000W1 = File(runUser1000Dir, "wayland-1")
        if (!runUser1000W1.exists()) {
            try {
                java.nio.file.Files.createSymbolicLink(
                    runUser1000W1.toPath(),
                    java.nio.file.Paths.get("/tmp/rt/wayland-1")
                )
            } catch (_: Throwable) {}
        }

        // Materialize network configuration files
        etcResolvConf.parentFile?.mkdirs()
        etcResolvConf.writeText(buildResolvConf())

        etcHosts.parentFile?.mkdirs()
        etcHosts.writeText("127.0.0.1 localhost\n::1 localhost\n")

        // Materialize synthetic /proc nodes
        procStat.parentFile?.mkdirs()
        procStat.writeText(generateSyntheticStat())
        procUptime.writeText(generateSyntheticUptime())
        procLoadavg.writeText("0.10 0.08 0.05 1/250 1000\n")
        procVersion.writeText("Linux version 6.6.0-alw-proot-aarch64 (antigravity@alw-workstation) (gcc version 14.2.1 20240910 (GCC)) #1 SMP PREEMPT Sun Nov 15 20:00:00 UTC 2026\n")

        // TASK-054: stage the empty world-readable /proc/bus/pci/devices node
        // (the gfxtest PCI pre-check must not EACCES-fatal on the PCI-less
        // SoC). The file itself is always staged; the bind over /proc/bus/pci
        // is added in getBindMounts() only when the host node is unreadable.
        if (!procBusPciDir.exists()) {
            procBusPciDir.mkdirs()
        }
        if (!procBusPciDevices.exists()) {
            procBusPciDevices.writeText("")
        }
        try {
            procBusPciDir.setReadable(true, false)
            procBusPciDir.setExecutable(true, false)
            procBusPciDevices.setReadable(true, false)
            procBusPciDevices.setWritable(false, false)
        } catch (_: Throwable) {}

        materializeSysfs()

        return this
    }

    /**
     * Materialises the fake power-supply / backlight nodes (TASK-025). RiceHostBridge
     * refreshes their contents from BatteryManager and the live window brightness.
     */
    private fun materializeSysfs() {
        val defaults = mapOf(
            "capacity" to "50",
            "status" to "Discharging",
            "present" to "1",
            "type" to "Battery",
            "voltage_now" to "4200000",
            "current_now" to "0",
            "temperature" to "300"
        )
        if (!sysPowerSupplyDir.exists()) sysPowerSupplyDir.mkdirs()
        for ((name, value) in defaults) {
            val file = File(sysPowerSupplyDir, name)
            if (!file.exists()) file.writeText("$value\n")
        }
        // Waybar/AGS require a uevent node to accept a power supply device.
        val powerUevent = File(sysPowerSupplyDir, "uevent")
        if (!powerUevent.exists()) {
            powerUevent.writeText(
                "POWER_SUPPLY_NAME=BAT0\n" +
                    "POWER_SUPPLY_TYPE=Battery\n" +
                    "POWER_SUPPLY_STATUS=Discharging\n" +
                    "POWER_SUPPLY_PRESENT=1\n" +
                    "POWER_SUPPLY_CAPACITY=50\n"
            )
        }

        if (!sysBacklightDir.exists()) sysBacklightDir.mkdirs()
        val backlightDefaults = mapOf(
            "brightness" to "50",
            "actual_brightness" to "50",
            "max_brightness" to "100"
        )
        for ((name, value) in backlightDefaults) {
            val file = File(sysBacklightDir, name)
            if (!file.exists()) file.writeText("$value\n")
        }
        val backlightUevent = File(sysBacklightDir, "uevent")
        if (!backlightUevent.exists()) backlightUevent.writeText("DEVTYPE=backlight\n")

        listOf(sysPowerSupplyDir, sysBacklightDir).forEach { dir ->
            try {
                dir.setReadable(true, false)
                dir.setExecutable(true, false)
            } catch (_: Throwable) {}
        }
    }

    private fun generateSyntheticStat(): String = buildString {
        appendLine("cpu  102345 5432 23456 1234567 1234 0 543 0 0 0")
        for (i in 0 until 8) {
            appendLine("cpu$i 12345 543 2345 154321 123 0 54 0 0 0")
        }
        appendLine("intr 1234567 0 0 0")
        appendLine("ctxt 2345678")
        appendLine("btime 1700000000")
        appendLine("processes 1234")
        appendLine("procs_running 1")
        appendLine("procs_blocked 0")
        appendLine("softirq 123456 0 54321 0 0 0 0 123 0 0 0")
    }

    private fun generateSyntheticUptime(): String {
        val uptimeSeconds = try {
            (SystemClock.elapsedRealtime() / 1000.0).coerceAtLeast(100.0)
        } catch (_: Throwable) {
            12345.67
        }
        val idleSeconds = uptimeSeconds * 6.0
        return String.format(java.util.Locale.US, "%.2f %.2f\n", uptimeSeconds, idleSeconds)
    }

    /**
     * Builds `/etc/resolv.conf` preferring active network DNS servers over public fallbacks.
     * Deduplicates entries while preserving order.
     */
    private fun buildResolvConf(): String {
        val dynamic = try {
            dnsServersProvider()
                .map { it.trim() }
                .filter { it.isNotEmpty() && !it.startsWith("127.") && it != "::1" }
        } catch (_: Throwable) {
            emptyList()
        }
        val servers = LinkedHashSet<String>(dynamic.size + 2)
        servers.addAll(dynamic)
        servers.add("1.1.1.1")
        servers.add("8.8.8.8")
        return servers.joinToString(separator = "\n", postfix = "\n") { "nameserver $it" }
    }

    /**
     * Computes all BindMounts to be passed to PRoot.
     * Synthetic proc nodes are only bound if host proc nodes are unreadable.
     */
    fun getBindMounts(): List<BindMount> {
        val mounts = mutableListOf<BindMount>()

        // 1. Host-backed writable directories
        mounts.add(BindMount(devShmDir.absolutePath, "/dev/shm"))
        mounts.add(BindMount(tmpDir.absolutePath, "/tmp"))
        mounts.add(BindMount(varTmpDir.absolutePath, "/var/tmp"))
        mounts.add(BindMount(runDir.absolutePath, "/run"))

        // 2. DNS and hosts
        mounts.add(BindMount(etcResolvConf.absolutePath, "/etc/resolv.conf"))
        mounts.add(BindMount(etcHosts.absolutePath, "/etc/hosts"))

        // 3. Fake sysfs trees for rice battery/backlight modules (TASK-025). Bind the
        //    parent directories: Waybar/AGS scan them to discover devices.
        mounts.add(BindMount(sysPowerSupplyDir.parentFile!!.absolutePath, "/sys/class/power_supply"))
        mounts.add(BindMount(sysBacklightDir.parentFile!!.absolutePath, "/sys/class/backlight"))

        // 4. Synthetic proc nodes (bound ONLY when host proc node is unreadable)
        val procNodes = listOf(
            "/proc/stat" to procStat,
            "/proc/uptime" to procUptime,
            "/proc/loadavg" to procLoadavg,
            "/proc/version" to procVersion
        )

        for ((hostNode, syntheticFile) in procNodes) {
            if (!hostProcChecker(hostNode)) {
                mounts.add(BindMount(syntheticFile.absolutePath, hostNode))
            }
        }

        // 5. PCI-less SoC overlay (TASK-054): bind the staged empty
        //    /proc/bus/pci over the host's root-owned EACCES node only when
        //    it is unreadable (mirrors the synthetic proc nodes above).
        //    Verified on-device that PRoot resolves this narrow bind under
        //    the /proc pseudo-mount regardless of -b registration order.
        if (!hostProcChecker("/proc/bus/pci/devices")) {
            mounts.add(BindMount(procBusPciDir.absolutePath, "/proc/bus/pci"))
        }

        return mounts
    }
}
