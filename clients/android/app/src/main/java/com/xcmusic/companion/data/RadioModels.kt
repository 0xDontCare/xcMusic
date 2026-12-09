package com.xcmusic.companion.data

import org.json.JSONArray
import org.json.JSONObject
import java.net.URI
import java.net.URLDecoder
import java.nio.charset.StandardCharsets
import java.util.Locale

enum class ThemeMode {
    DARK, LIGHT, SYSTEM
}

data class ServerProfile(
    val id: String,
    val baseUrl: String,
    val stationName: String = "xcMusic Radio",
    val certFingerprint: String = "",
    val token: String = "",
    val username: String = "",
    val canControl: Boolean = false,
    val canDownload: Boolean = false,
    val isGuestListenOnly: Boolean = false,
    val sessionId: Long = 0L
) {
    val isAuthenticated: Boolean
        get() = token.isNotBlank() && !isGuestListenOnly

    val isHttps: Boolean
        get() = baseUrl.startsWith("https://", ignoreCase = true)

    val isPinnedSelfSigned: Boolean
        get() = isHttps && certFingerprint.length == 64
}

data class ParsedPairingUri(
    val baseUrl: String,
    val code: String,
    val certFingerprint: String = ""
)

data class RadioInfo(
    val app: String = "xcMusic",
    val version: String = "",
    val apiVersion: String = "1.0",
    val apiMajor: Int = 1,
    val apiMinor: Int = 0,
    val stationName: String = "xcMusic Radio",
    val broadcasting: Boolean = false,
    val publicStream: Boolean = true,
    val bitrateKbps: Int = 128,
    val codec: String = "opus",
    val listeners: Int = 0,
    val streamPath: String = "/stream.ogg",
    val eventsPath: String = "/radio/v1/events",
    val tls: Boolean = false,
    val certFingerprint: String = ""
)

data class RadioUser(
    val userId: Long = 0L,
    val username: String = "",
    val canControl: Boolean = false,
    val canDownload: Boolean = false
)

data class PairResponse(
    val token: String,
    val sessionId: Long,
    val stationName: String,
    val user: RadioUser
)

data class RadioTrack(
    val trackId: String = "0",
    val title: String = "",
    val artist: String = "",
    val album: String = "",
    val albumArtist: String = "",
    val genre: String = "",
    val codec: String = "",
    val year: Int = 0,
    val trackNum: Int = 0,
    val discNum: Int = 1,
    val durationSec: Double = 0.0,
    val bitrateKbps: Int = 0,
    val sampleRateHz: Int = 44100,
    val fileSizeBytes: Long = 0L,
    val bpm: Double = 0.0,
    val camelotKey: Int = 7,
    val keyLabel: String = "",
    val hasMir: Boolean = false,
    val source: String = "Local",
    val canDownload: Boolean = false,
    val queueIndex: Int = -1
) {
    val displayTitle: String
        get() = title.ifBlank { "Untitled Track" }

    val displayArtist: String
        get() = artist.ifBlank { "Unknown Artist" }
}

data class NowPlayingState(
    val stationName: String = "xcMusic Radio",
    val broadcasting: Boolean = false,
    val publicStream: Boolean = true,
    val bitrateKbps: Int = 128,
    val listeners: Int = 0,
    val playbackStatus: String = "stopped", // "playing", "paused", "stopped"
    val elapsedSec: Double = 0.0,
    val durationSec: Double = 0.0,
    val shuffle: Boolean = false,
    val repeatMode: String = "all", // "off", "all", "one"
    val autodjEnabled: Boolean = false,
    val autodjPoolReady: Boolean = false,
    val autodjBlockReason: String = "",
    val autodjSourceIdx: Int = 0,
    val autodjAllowFx: Boolean = true,
    val autodjActiveTemplate: String = "",
    val autodjHasPlan: Boolean = false,
    val autodjTransitionActive: Boolean = false,
    val autodjTransitionProgress: Float = 0f,
    val autodjPlannedTemplate: String = "",
    val autodjOutCueSec: Double = 0.0,
    val autodjInCueSec: Double = 0.0,
    val autodjOverlapBars: Int = 0,
    val autodjNextTrack: RadioTrack? = null,
    val musicSquareEnabled: Boolean = false,
    val musicSquareValence: Float = 0.5f,
    val musicSquareArousal: Float = 0.5f,
    val musicSquareSharpness: Float = 0.35f,
    val muteLocalSpeakers: Boolean = false,
    val activeQueuePos: Int = -1,
    val queueLength: Int = 0,
    val track: RadioTrack? = null
)

data class RadioArtistSummary(
    val artist: String,
    val tracks: Int,
    val durationSec: Double
)

data class RadioAlbumSummary(
    val album: String,
    val artist: String,
    val year: Int,
    val tracks: Int,
    val durationSec: Double
)

data class RadioPlaylistSummary(
    val playlistId: Long,
    val name: String,
    val trackCount: Int
)

data class LibraryTracksPage(
    val total: Int,
    val offset: Int,
    val limit: Int,
    val tracks: List<RadioTrack>
)

data class QueueSnapshot(
    val activeQueuePos: Int,
    val items: List<RadioTrack>
)

enum class DownloadStatus {
    QUEUED, DOWNLOADING, COMPLETED, FAILED, CANCELLED
}

data class TrackDownloadItem(
    val id: String,
    val trackId: String,
    val title: String,
    val artist: String,
    val album: String,
    val filename: String,
    val progress: Float = 0f,
    val bytesDownloaded: Long = 0L,
    val totalBytes: Long = 0L,
    val status: DownloadStatus = DownloadStatus.QUEUED,
    val contentUri: String = "",
    val relativePath: String = "",
    val errorMsg: String = ""
)

object PairingUriParser {
    fun normalizeBaseUrl(raw: String): String {
        var s = raw.trim()
        if (s.isEmpty()) return ""
        if (!s.contains("://")) {
            s = "http://$s"
        }
        while (s.endsWith("/")) {
            s = s.dropLast(1)
        }
        return try {
            val u = URI(s)
            val scheme = (u.scheme ?: return "").lowercase(Locale.US)
            if (scheme != "http" && scheme != "https") return ""
            val host = u.host ?: return ""
            val portPart = if (u.port > 0) ":${u.port}" else ""
            val pathPart = (u.rawPath ?: "").trimEnd('/')
            "$scheme://$host$portPart$pathPart"
        } catch (_: Exception) {
            ""
        }
    }

    fun normalizePairingCode(raw: String): String {
        val cleaned = raw.uppercase(Locale.US).filter { it.isLetterOrDigit() }
        return if (cleaned.length == 8) {
            "${cleaned.substring(0, 4)}-${cleaned.substring(4, 8)}"
        } else {
            cleaned
        }
    }

    fun normalizeFingerprint(raw: String): String {
        val hex = raw.trim().lowercase(Locale.US).filter { it in '0'..'9' || it in 'a'..'f' }
        return if (hex.length == 64) hex else ""
    }

    /**
     * Parses `xcmusic-radio://pair?url=...&code=...[&fp=...]` QR codes and deep links.
     */
    fun parse(rawUri: String): ParsedPairingUri? {
        val trimmed = rawUri.trim()
        if (!trimmed.startsWith("xcmusic-radio://", ignoreCase = true)) return null
        val qIdx = trimmed.indexOf('?')
        if (qIdx < 0 || qIdx + 1 >= trimmed.length) return null
        val query = trimmed.substring(qIdx + 1)
        val params = mutableMapOf<String, String>()
        for (pair in query.split('&')) {
            val eq = pair.indexOf('=')
            if (eq <= 0) continue
            val k = urlDecode(pair.substring(0, eq)).lowercase(Locale.US)
            val v = urlDecode(pair.substring(eq + 1))
            params[k] = v
        }
        val baseUrl = normalizeBaseUrl(params["url"] ?: return null)
        val code = normalizePairingCode(params["code"] ?: return null)
        if (baseUrl.isEmpty() || code.filter { it.isLetterOrDigit() }.length < 6) return null
        val fp = normalizeFingerprint(params["fp"] ?: "")
        return ParsedPairingUri(baseUrl = baseUrl, code = code, certFingerprint = fp)
    }

    private fun urlDecode(s: String): String =
        try {
            URLDecoder.decode(s, StandardCharsets.UTF_8.name())
        } catch (_: Exception) {
            s
        }
}

object RadioJsonParsers {
    fun parseInfo(obj: JSONObject): RadioInfo = RadioInfo(
        app = obj.optString("app", "xcMusic"),
        version = obj.optString("version", ""),
        apiVersion = obj.optString("api_version", "1.0").ifBlank { "1.0" },
        apiMajor = obj.optInt("api_major", 1),
        apiMinor = obj.optInt("api_minor", 0),
        stationName = obj.optString("station_name", "xcMusic Radio").ifBlank { "xcMusic Radio" },
        broadcasting = obj.optBoolean("broadcasting", false),
        publicStream = obj.optBoolean("public_stream", true),
        bitrateKbps = obj.optInt("bitrate_kbps", 128),
        codec = obj.optString("codec", "opus"),
        listeners = obj.optInt("listeners", 0),
        streamPath = obj.optString("stream_path", "/stream.ogg"),
        eventsPath = obj.optString("events_path", "/radio/v1/events"),
        tls = obj.optBoolean("tls", false),
        certFingerprint = PairingUriParser.normalizeFingerprint(obj.optString("cert_fingerprint", ""))
    )

    fun parseUser(obj: JSONObject): RadioUser = RadioUser(
        userId = obj.optLong("user_id", 0L),
        username = obj.optString("username", ""),
        canControl = obj.optBoolean("can_control", false),
        canDownload = obj.optBoolean("can_download", false)
    )

    fun parseTrack(obj: JSONObject): RadioTrack {
        val idRaw = obj.opt("track_id")
        val idStr = when (idRaw) {
            null, JSONObject.NULL -> "0"
            else -> idRaw.toString()
        }
        return RadioTrack(
            trackId = idStr,
            title = obj.optString("title", ""),
            artist = obj.optString("artist", ""),
            album = obj.optString("album", ""),
            albumArtist = obj.optString("album_artist", ""),
            genre = obj.optString("genre", ""),
            codec = obj.optString("codec", ""),
            year = obj.optInt("year", 0),
            trackNum = obj.optInt("track_num", 0),
            discNum = obj.optInt("disc_num", 1),
            durationSec = obj.optDouble("duration_sec", 0.0).takeIf { it.isFinite() } ?: 0.0,
            bitrateKbps = obj.optInt("bitrate_kbps", 0),
            sampleRateHz = obj.optInt("sample_rate_hz", 44100),
            fileSizeBytes = obj.optLong("file_size_bytes", 0L),
            bpm = obj.optDouble("bpm", 0.0).takeIf { it.isFinite() } ?: 0.0,
            camelotKey = obj.optInt("camelot_key", 7),
            keyLabel = obj.optString("key_label", ""),
            hasMir = obj.optBoolean("has_mir", false),
            source = obj.optString("source", "Local"),
            canDownload = obj.optBoolean("can_download", false),
            queueIndex = obj.optInt("index", -1)
        )
    }

    fun parseNowPlaying(obj: JSONObject): NowPlayingState {
        val trackObj = obj.optJSONObject("track")
        val nextTrackObj = obj.optJSONObject("autodj_next_track")
        return NowPlayingState(
            stationName = obj.optString("station_name", "xcMusic Radio").ifBlank { "xcMusic Radio" },
            broadcasting = obj.optBoolean("broadcasting", false),
            publicStream = obj.optBoolean("public_stream", true),
            bitrateKbps = obj.optInt("bitrate_kbps", 128),
            listeners = obj.optInt("listeners", 0),
            playbackStatus = obj.optString("playback_status", "stopped"),
            elapsedSec = (obj.optDouble("elapsed_sec", 0.0).takeIf { it.isFinite() } ?: 0.0).coerceAtLeast(0.0),
            durationSec = (obj.optDouble("duration_sec", 0.0).takeIf { it.isFinite() } ?: 0.0).coerceAtLeast(0.0),
            shuffle = obj.optBoolean("shuffle", false),
            repeatMode = obj.optString("repeat_mode", "all"),
            autodjEnabled = obj.optBoolean("autodj_enabled", false),
            autodjPoolReady = obj.optBoolean("autodj_pool_ready", false),
            autodjBlockReason = obj.optString("autodj_block_reason", ""),
            autodjSourceIdx = obj.optInt("autodj_source_idx", 0).coerceIn(0, 2),
            autodjAllowFx = obj.optBoolean("autodj_allow_fx", true),
            autodjActiveTemplate = obj.optString("autodj_active_template", ""),
            autodjHasPlan = obj.optBoolean("autodj_has_plan", false),
            autodjTransitionActive = obj.optBoolean("autodj_transition_active", false),
            autodjTransitionProgress = (obj.optDouble("autodj_transition_progress", 0.0).toFloat()).coerceIn(0f, 1f),
            autodjPlannedTemplate = obj.optString("autodj_planned_template", ""),
            autodjOutCueSec = (obj.optDouble("autodj_out_cue_sec", 0.0).takeIf { it.isFinite() } ?: 0.0).coerceAtLeast(0.0),
            autodjInCueSec = (obj.optDouble("autodj_in_cue_sec", 0.0).takeIf { it.isFinite() } ?: 0.0).coerceAtLeast(0.0),
            autodjOverlapBars = obj.optInt("autodj_overlap_bars", 0).coerceAtLeast(0),
            autodjNextTrack = nextTrackObj?.let { parseTrack(it) },
            musicSquareEnabled = obj.optBoolean("music_square_enabled", false),
            musicSquareValence = (obj.optDouble("music_square_valence", 0.5).toFloat()).coerceIn(0f, 1f),
            musicSquareArousal = (obj.optDouble("music_square_arousal", 0.5).toFloat()).coerceIn(0f, 1f),
            musicSquareSharpness = (obj.optDouble("music_square_sharpness", 0.35).toFloat()).coerceIn(0f, 1f),
            muteLocalSpeakers = obj.optBoolean("mute_local_speakers", false),
            activeQueuePos = obj.optInt("active_queue_pos", -1),
            queueLength = obj.optInt("queue_length", 0),
            track = trackObj?.let { parseTrack(it) }
        )
    }

    fun parseTracksArray(arr: JSONArray?): List<RadioTrack> {
        if (arr == null) return emptyList()
        val list = ArrayList<RadioTrack>(arr.length())
        for (i in 0 until arr.length()) {
            arr.optJSONObject(i)?.let { list.add(parseTrack(it)) }
        }
        return list
    }

    fun formatDuration(seconds: Double): String {
        val total = seconds.toLong().coerceAtLeast(0L)
        val hrs = total / 3600L
        val mins = (total % 3600L) / 60L
        val secs = total % 60L
        return if (hrs > 0L) {
            String.format(Locale.US, "%d:%02d:%02d", hrs, mins, secs)
        } else {
            String.format(Locale.US, "%02d:%02d", mins, secs)
        }
    }
}
