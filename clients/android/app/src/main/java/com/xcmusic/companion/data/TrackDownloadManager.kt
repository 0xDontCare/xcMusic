package com.xcmusic.companion.data

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import okhttp3.Call
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

/**
 * Opt-in Track Download Manager (host `can_download` gated).
 * Saves downloaded tracks cleanly to public `Music/xcMusic/<Artist>/<Album>/` via Android MediaStore
 * so external local Android music players (VLC, Poweramp, Musicolet, etc.) pick them up immediately.
 */
class TrackDownloadManager(
    private val context: Context,
    private val scope: CoroutineScope
) {
    private val _downloads = MutableStateFlow<List<TrackDownloadItem>>(emptyList())
    val downloads: StateFlow<List<TrackDownloadItem>> = _downloads.asStateFlow()

    private val activeCalls = ConcurrentHashMap<String, Call>()
    private val activeJobs = ConcurrentHashMap<String, Job>()

    fun enqueueDownload(client: RadioApiClient, track: RadioTrack): String {
        val dlId = UUID.randomUUID().toString()
        val ext = guessExtension(track.codec)
        val safeBase = sanitizeSegment(
            buildString {
                if (track.trackNum > 0) append(String.format("%02d - ", track.trackNum))
                append(track.displayTitle)
            }
        )
        val initialFilename = "$safeBase$ext"
        val item = TrackDownloadItem(
            id = dlId,
            trackId = track.trackId,
            title = track.displayTitle,
            artist = track.displayArtist,
            album = track.album.ifBlank { "Singles" },
            filename = initialFilename,
            totalBytes = track.fileSizeBytes,
            status = DownloadStatus.QUEUED
        )
        _downloads.update { listOf(item) + it }

        val job = scope.launch(Dispatchers.IO) {
            runDownload(dlId, client, track, initialFilename)
        }
        activeJobs[dlId] = job
        return dlId
    }

    fun cancelDownload(downloadId: String) {
        activeCalls.remove(downloadId)?.cancel()
        activeJobs.remove(downloadId)?.cancel()
        updateItem(downloadId) {
            it.copy(status = DownloadStatus.CANCELLED, errorMsg = "Cancelled")
        }
    }

    fun clearFinished() {
        _downloads.update { list ->
            list.filter { it.status == DownloadStatus.QUEUED || it.status == DownloadStatus.DOWNLOADING }
        }
    }

    private fun runDownload(
        dlId: String,
        client: RadioApiClient,
        track: RadioTrack,
        fallbackFilename: String
    ) {
        updateItem(dlId) { it.copy(status = DownloadStatus.DOWNLOADING, errorMsg = "") }
        val req = client.buildDownloadRequest(track.trackId)
        val call = client.rawClient().newCall(req)
        activeCalls[dlId] = call

        var createdUri: Uri? = null
        try {
            call.execute().use { resp ->
                if (!resp.isSuccessful) {
                    val msg = when (resp.code) {
                        403 -> "Download permission disabled for your account on host."
                        404 -> "Track file is unavailable on host or LAN peer."
                        else -> "Download failed (HTTP ${resp.code})"
                    }
                    updateItem(dlId) { it.copy(status = DownloadStatus.FAILED, errorMsg = msg) }
                    return
                }
                val body = resp.body ?: throw IllegalStateException("Empty download body")
                val mime = resp.header("Content-Type")?.substringBefore(';')?.trim()
                    ?: guessMime(track.codec)
                val serverName = extractDispositionFilename(resp.header("Content-Disposition"))
                val finalFilename = sanitizeFilename(serverName ?: fallbackFilename)
                val totalLen = resp.header("Content-Length")?.toLongOrNull()
                    ?: body.contentLength().takeIf { it > 0L }
                    ?: track.fileSizeBytes

                val artistDir = sanitizeSegment(track.displayArtist)
                val albumDir = sanitizeSegment(track.album.ifBlank { "Singles" })
                val relDir = "${Environment.DIRECTORY_MUSIC}/xcMusic/$artistDir/$albumDir"

                val (outStream, targetUri) = openMediaStoreOutput(finalFilename, mime, relDir)
                createdUri = targetUri
                outStream.use { out ->
                    body.byteStream().use { input ->
                        val buf = ByteArray(32 * 1024)
                        var copied = 0L
                        var lastEmit = 0L
                        while (true) {
                            if (!scope.isActive || call.isCanceled()) {
                                throw java.io.InterruptedIOException("Cancelled")
                            }
                            val n = input.read(buf)
                            if (n < 0) break
                            if (n == 0) continue
                            out.write(buf, 0, n)
                            copied += n
                            val now = System.currentTimeMillis()
                            if (now - lastEmit >= 120L || (totalLen > 0L && copied >= totalLen)) {
                                lastEmit = now
                                val pct = if (totalLen > 0L) (copied.toFloat() / totalLen.toFloat()).coerceIn(0f, 1f) else 0f
                                updateItem(dlId) {
                                    it.copy(
                                        filename = finalFilename,
                                        bytesDownloaded = copied,
                                        totalBytes = maxOf(totalLen, copied),
                                        progress = pct
                                    )
                                }
                            }
                        }
                        out.flush()
                        finishMediaStoreEntry(targetUri)
                        updateItem(dlId) {
                            it.copy(
                                filename = finalFilename,
                                bytesDownloaded = copied,
                                totalBytes = maxOf(totalLen, copied),
                                progress = 1f,
                                status = DownloadStatus.COMPLETED,
                                contentUri = targetUri.toString(),
                                relativePath = "$relDir/$finalFilename"
                            )
                        }
                    }
                }
            }
        } catch (e: Exception) {
            // Delete partial MediaStore entry on failure or cancellation
            createdUri?.let { uri ->
                if (uri.scheme == "content") {
                    try {
                        context.contentResolver.delete(uri, null, null)
                    } catch (_: Exception) {
                    }
                }
            }
            if (!call.isCanceled()) {
                updateItem(dlId) {
                    it.copy(status = DownloadStatus.FAILED, errorMsg = e.message ?: "Download failed")
                }
            }
        } finally {
            activeCalls.remove(dlId)
            activeJobs.remove(dlId)
        }
    }

    private fun openMediaStoreOutput(
        filename: String,
        mimeType: String,
        relDir: String
    ): Pair<OutputStream, Uri> {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val values = ContentValues().apply {
                put(MediaStore.Audio.Media.DISPLAY_NAME, filename)
                put(MediaStore.Audio.Media.MIME_TYPE, mimeType)
                put(MediaStore.Audio.Media.RELATIVE_PATH, relDir)
                put(MediaStore.Audio.Media.IS_PENDING, 1)
            }
            val resolver = context.contentResolver
            val uri = resolver.insert(MediaStore.Audio.Media.EXTERNAL_CONTENT_URI, values)
                ?: throw IllegalStateException("Failed to create MediaStore entry in $relDir")
            val os = resolver.openOutputStream(uri)
                ?: throw IllegalStateException("Failed to open output stream for $uri")
            return os to uri
        } else {
            @Suppress("DEPRECATION")
            val musicRoot = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MUSIC)
            val sub = relDir.removePrefix("${Environment.DIRECTORY_MUSIC}/")
            val dir = File(musicRoot, sub)
            if (!dir.exists()) dir.mkdirs()
            val outFile = File(dir, filename)
            return FileOutputStream(outFile) to Uri.fromFile(outFile)
        }
    }

    private fun finishMediaStoreEntry(uri: Uri) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q && uri.scheme == "content") {
            val values = ContentValues().apply {
                put(MediaStore.Audio.Media.IS_PENDING, 0)
            }
            context.contentResolver.update(uri, values, null, null)
        }
    }

    private fun updateItem(dlId: String, transform: (TrackDownloadItem) -> TrackDownloadItem) {
        _downloads.update { list ->
            list.map { if (it.id == dlId) transform(it) else it }
        }
    }

    companion object {
        private fun sanitizeSegment(raw: String): String =
            raw.trim()
                .replace(Regex("[\\\\/:*?\"<>|]"), "_")
                .replace(Regex("\\s+"), " ")
                .take(80)
                .ifBlank { "Unknown" }

        private fun sanitizeFilename(raw: String): String =
            raw.trim()
                .replace(Regex("[\\\\/:*?\"<>|]"), "_")
                .take(120)
                .ifBlank { "track.audio" }

        private fun extractDispositionFilename(header: String?): String? {
            if (header.isNullOrBlank()) return null
            val m = Regex("""filename="([^"]+)"""").find(header)
                ?: Regex("""filename=([^;\s]+)""").find(header)
            return m?.groupValues?.getOrNull(1)?.trim()
        }

        private fun guessExtension(codec: String): String = when (codec.uppercase()) {
            "FLAC" -> ".flac"
            "MP3" -> ".mp3"
            "OPUS" -> ".opus"
            "VORBIS" -> ".ogg"
            "WAV" -> ".wav"
            "AIFF" -> ".aiff"
            else -> ".ogg"
        }

        private fun guessMime(codec: String): String = when (codec.uppercase()) {
            "FLAC" -> "audio/flac"
            "MP3" -> "audio/mpeg"
            "OPUS", "VORBIS" -> "audio/ogg"
            "WAV" -> "audio/wav"
            "AIFF" -> "audio/aiff"
            else -> "application/octet-stream"
        }
    }
}
