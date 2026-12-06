package com.alw.workstation.core.proot.driver

import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import java.security.MessageDigest

/**
 * Release metadata for external Mesa Turnip driver packages.
 */
data class DriverRelease(
    val version: String,
    val releaseTag: String,
    val downloadUrl: String,
    val archiveName: String,
    val sha256Checksum: String,
    val supportedGpus: List<String> = listOf("Adreno 825 (A8xx)", "Snapdragon 8s Gen 4"),
    val apiVersion: String = "1.4.0",
    val isRecommended: Boolean = true,
    val notes: String = ""
)

/**
 * Client for discovering and downloading verified Mesa Turnip KGSL driver releases.
 */
class GitHubReleaseFetcher(
    private val streamOpener: (String) -> InputStream = { url -> java.net.URL(url).openStream() }
) {
    companion object {
        /** Curated Mesa 27.0+ Turnip KGSL Linux glibc releases supporting Snapdragon 8s Gen 4 (Adreno 825) */
        val CURATED_RELEASES = listOf(
            DriverRelease(
                version = "turnip-v27.0.0-20261205-r4-a8xx",
                releaseTag = "v27.0.0-20261205-r4",
                downloadUrl = "https://github.com/The412Banner/Banners-Turnip/releases/download/v27.0.0-20261205-r4/Turnip-v27.0.0-20261205-r4-A8xx-Linux.zip",
                archiveName = "Turnip-v27.0.0-20261205-r4-A8xx-Linux.zip",
                sha256Checksum = "3b6774ff0a17baa7bf31225d77e63491f4f5ede4000d67291bebf0a1f4011f56",
                supportedGpus = listOf("Adreno 825 (A8xx)", "Snapdragon 8s Gen 4"),
                apiVersion = "1.4.0",
                isRecommended = true,
                notes = "Banners-Turnip Mesa 27.0.0 KGSL Linux glibc driver with native Adreno 825 (A8xx) Vulkan 1.4 support."
            ),
            DriverRelease(
                version = "turnip-v27.0.0-20261205-r4-aio",
                releaseTag = "v27.0.0-20261205-r4",
                downloadUrl = "https://github.com/The412Banner/Banners-Turnip/releases/download/v27.0.0-20261205-r4/Turnip-v27.0.0-20261205-r4-Banners-AIO-Linux.zip",
                archiveName = "Turnip-v27.0.0-20261205-r4-Banners-AIO-Linux.zip",
                sha256Checksum = "",
                supportedGpus = listOf("Adreno 7xx/8xx"),
                apiVersion = "1.4.0",
                isRecommended = false,
                notes = "Banners-Turnip Mesa 27.0.0 AIO Linux glibc build."
            )
        )
    }

    fun listAvailableReleases(): List<DriverRelease> {
        return CURATED_RELEASES
    }

    fun findReleaseByVersion(version: String): DriverRelease? {
        return CURATED_RELEASES.find { it.version == version }
    }

    fun computeSha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { fis ->
            val buf = ByteArray(65536)
            var n: Int
            while (fis.read(buf).also { n = it } != -1) {
                digest.update(buf, 0, n)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    fun verifyChecksum(file: File, expectedSha256: String): Boolean {
        val actual = computeSha256(file)
        return actual.equals(expectedSha256.trim(), ignoreCase = true)
    }

    fun downloadRelease(
        release: DriverRelease,
        destinationFile: File,
        onProgress: ((bytesRead: Long, totalBytes: Long) -> Unit)? = null
    ): File {
        destinationFile.parentFile?.mkdirs()
        streamOpener(release.downloadUrl).use { input ->
            FileOutputStream(destinationFile).use { output ->
                val buffer = ByteArray(65536)
                var bytesRead: Int
                var total: Long = 0
                while (input.read(buffer).also { bytesRead = it } != -1) {
                    output.write(buffer, 0, bytesRead)
                    total += bytesRead
                    onProgress?.invoke(total, -1L)
                }
            }
        }

        if (!verifyChecksum(destinationFile, release.sha256Checksum)) {
            destinationFile.delete()
            throw SecurityException(
                "SHA256 checksum verification failed for ${release.archiveName}."
            )
        }

        return destinationFile
    }
}
