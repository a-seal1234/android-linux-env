package com.alw.workstation.core.proot

import com.alw.workstation.core.proot.model.BindMount
import com.alw.workstation.core.session.model.StackProfile
import java.io.File

/**
 * TASK-037 Phase 1: Wires the standalone FUSE Virtual Soft Symlink Engine (`libalw_vfs.so`)
 * into PRoot and LD_FAST launches without modifying `libvfs_preload.c`.
 *
 * Exports `ALW_VFS_DB` and `ALW_VFS_PREFIXES` and bind-mounts `<filesDir>/vfs_db` to
 * `/opt/alw/vfs` for PRoot sessions.
 */
class FuseSymlinkContributor(
    private val dirs: RuntimeDirectories,
    private val useHostDbPath: Boolean = false
) : ProotLaunchContributor {

    override val priority: Int = 55

    override fun extraBindMounts(
        profile: StackProfile,
        rootfsDir: File,
        dirs: RuntimeDirectories
    ): List<BindMount> {
        val dbDir = File(dirs.filesDir, "vfs_db")
        if (!dbDir.exists()) {
            dbDir.mkdirs()
        }
        return listOf(
            BindMount(
                hostPath = dbDir.absolutePath,
                guestPath = GUEST_VFS_DIR
            )
        )
    }

    override fun extraEnvVars(
        profile: StackProfile,
        dirs: RuntimeDirectories
    ): Map<String, String> {
        val dbDir = File(dirs.filesDir, "vfs_db")
        if (!dbDir.exists()) {
            dbDir.mkdirs()
        }
        val dbPath = if (useHostDbPath) {
            File(dbDir, WAL_FILENAME).absolutePath
        } else {
            "$GUEST_VFS_DIR/$WAL_FILENAME"
        }
        val env = mutableMapOf(
            "ALW_VFS_DB" to dbPath,
            "ALW_VFS_PREFIXES" to DEFAULT_PREFIXES
        )
        val guestLib = File(dirs.getRootfsDir(profile.distro.rootfsId), "usr/lib/$LIB_FILENAME")
        if (guestLib.isFile) {
            env["ALW_VFS_LIB"] = if (useHostDbPath) guestLib.absolutePath else "/usr/lib/$LIB_FILENAME"
        }
        return env
    }

    companion object {
        const val GUEST_VFS_DIR = "/opt/alw/vfs"
        const val WAL_FILENAME = "symlinks.wal"
        const val LIB_FILENAME = "libalw_vfs.so"
        const val DEFAULT_PREFIXES = "/sdcard:/storage/emulated/0"
    }
}
