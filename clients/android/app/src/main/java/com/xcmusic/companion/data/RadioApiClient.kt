package com.xcmusic.companion.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import okhttp3.sse.EventSource
import okhttp3.sse.EventSourceListener
import okhttp3.sse.EventSources
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException

class RadioApiException(
    val statusCode: Int,
    val errorCode: String,
    override val message: String
) : IOException(message)

/**
 * Full Companion API client for xcMusic Live Radio (`/radio/v1/` endpoints) + live SSE subscriber.
 * Enforces read-only library boundaries and supports both HTTP/CA-HTTPS and QR-pinned TLS.
 */
class RadioApiClient(
    val baseUrl: String,
    val token: String = "",
    val certFingerprint: String = "",
    private val httpClient: OkHttpClient = PinningOkHttpFactory.createClient(certFingerprint)
) {
    private val jsonMediaType = "application/json; charset=utf-8".toMediaType()

    private fun buildUrl(path: String, queryParams: Map<String, String> = emptyMap()): String {
        val raw = "${baseUrl.trimEnd('/')}$path"
        if (queryParams.isEmpty()) return raw
        val parsed = raw.toHttpUrlOrNull() ?: return raw
        val b = parsed.newBuilder()
        for ((k, v) in queryParams) {
            if (v.isNotEmpty()) b.addQueryParameter(k, v)
        }
        return b.build().toString()
    }

    private fun requestBuilder(url: String): Request.Builder {
        val b = Request.Builder().url(url)
        if (token.isNotBlank()) {
            b.header("Authorization", "Bearer $token")
        }
        return b
    }

    private fun executeJson(req: Request): JSONObject {
        httpClient.newCall(req).execute().use { resp ->
            val bodyStr = resp.body?.string().orEmpty()
            val parsed = try {
                if (bodyStr.isNotBlank()) JSONObject(bodyStr) else JSONObject()
            } catch (_: Exception) {
                JSONObject()
            }
            if (!resp.isSuccessful) {
                val errCode = parsed.optString("error", "http_${resp.code}")
                val detail = parsed.optString("detail", "")
                val msg = if (detail.isNotBlank()) detail else "$errCode (HTTP ${resp.code})"
                throw RadioApiException(resp.code, errCode, msg)
            }
            return parsed
        }
    }

    suspend fun getInfo(): RadioInfo = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/info")).get().build())
        RadioJsonParsers.parseInfo(obj)
    }

    suspend fun pair(code: String, deviceName: String): PairResponse = withContext(Dispatchers.IO) {
        val payload = JSONObject()
            .put("code", PairingUriParser.normalizePairingCode(code))
            .put("device_name", deviceName.take(80).ifBlank { "Android Companion" })
        val req = Request.Builder()
            .url(buildUrl("/radio/v1/auth/pair"))
            .post(payload.toString().toRequestBody(jsonMediaType))
            .build()
        val obj = executeJson(req)
        val userObj = obj.optJSONObject("user") ?: JSONObject()
        PairResponse(
            token = obj.optString("token", ""),
            sessionId = obj.optLong("session_id", 0L),
            stationName = obj.optString("station_name", "xcMusic Radio").ifBlank { "xcMusic Radio" },
            user = RadioJsonParsers.parseUser(userObj)
        )
    }

    suspend fun getAuthMe(): Pair<Long, RadioUser> = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/auth/me")).get().build())
        val userObj = obj.optJSONObject("user") ?: JSONObject()
        obj.optLong("session_id", 0L) to RadioJsonParsers.parseUser(userObj)
    }

    suspend fun logout(): Boolean = withContext(Dispatchers.IO) {
        try {
            val req = requestBuilder(buildUrl("/radio/v1/auth/logout"))
                .post("{}".toRequestBody(jsonMediaType))
                .build()
            executeJson(req)
            true
        } catch (_: Exception) {
            false
        }
    }

    suspend fun getNowPlaying(): NowPlayingState = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/now-playing")).get().build())
        RadioJsonParsers.parseNowPlaying(obj)
    }

    suspend fun fetchArtworkBytes(trackIdOrCurrent: String = "current"): ByteArray? = withContext(Dispatchers.IO) {
        val path = "/radio/v1/artwork/$trackIdOrCurrent"
        val req = requestBuilder(buildUrl(path)).get().build()
        try {
            httpClient.newCall(req).execute().use { resp ->
                if (!resp.isSuccessful) return@withContext null
                resp.body?.bytes()
            }
        } catch (_: Exception) {
            null
        }
    }

    suspend fun getLibraryTracks(
        query: String = "",
        artist: String = "",
        album: String = "",
        offset: Int = 0,
        limit: Int = 100
    ): LibraryTracksPage = withContext(Dispatchers.IO) {
        val params = LinkedHashMap<String, String>()
        if (query.isNotBlank()) params["q"] = query
        if (artist.isNotBlank()) params["artist"] = artist
        if (album.isNotBlank()) params["album"] = album
        params["offset"] = offset.coerceAtLeast(0).toString()
        params["limit"] = limit.coerceIn(1, 500).toString()
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/library/tracks", params)).get().build())
        LibraryTracksPage(
            total = obj.optInt("total", 0),
            offset = obj.optInt("offset", offset),
            limit = obj.optInt("limit", limit),
            tracks = RadioJsonParsers.parseTracksArray(obj.optJSONArray("tracks"))
        )
    }

    suspend fun getLibraryArtists(): List<RadioArtistSummary> = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/library/artists")).get().build())
        val arr = obj.optJSONArray("artists") ?: return@withContext emptyList()
        val out = ArrayList<RadioArtistSummary>(arr.length())
        for (i in 0 until arr.length()) {
            val it = arr.optJSONObject(i) ?: continue
            out.add(
                RadioArtistSummary(
                    artist = it.optString("artist", "Unknown Artist"),
                    tracks = it.optInt("tracks", 0),
                    durationSec = it.optDouble("duration_sec", 0.0)
                )
            )
        }
        out
    }

    suspend fun getLibraryAlbums(artistFilter: String = ""): List<RadioAlbumSummary> = withContext(Dispatchers.IO) {
        val params = if (artistFilter.isNotBlank()) mapOf("artist" to artistFilter) else emptyMap()
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/library/albums", params)).get().build())
        val arr = obj.optJSONArray("albums") ?: return@withContext emptyList()
        val out = ArrayList<RadioAlbumSummary>(arr.length())
        for (i in 0 until arr.length()) {
            val it = arr.optJSONObject(i) ?: continue
            out.add(
                RadioAlbumSummary(
                    album = it.optString("album", "Unknown Album"),
                    artist = it.optString("artist", ""),
                    year = it.optInt("year", 0),
                    tracks = it.optInt("tracks", 0),
                    durationSec = it.optDouble("duration_sec", 0.0)
                )
            )
        }
        out
    }

    suspend fun getPlaylists(): List<RadioPlaylistSummary> = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/playlists")).get().build())
        val arr = obj.optJSONArray("playlists") ?: return@withContext emptyList()
        val out = ArrayList<RadioPlaylistSummary>(arr.length())
        for (i in 0 until arr.length()) {
            val it = arr.optJSONObject(i) ?: continue
            out.add(
                RadioPlaylistSummary(
                    playlistId = it.optLong("playlist_id", 0L),
                    name = it.optString("name", "Playlist"),
                    trackCount = it.optInt("track_count", 0)
                )
            )
        }
        out
    }

    suspend fun getPlaylistTracks(playlistId: Long): List<RadioTrack> = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/playlists/$playlistId")).get().build())
        RadioJsonParsers.parseTracksArray(obj.optJSONArray("tracks"))
    }

    suspend fun getQueue(): QueueSnapshot = withContext(Dispatchers.IO) {
        val obj = executeJson(requestBuilder(buildUrl("/radio/v1/queue")).get().build())
        QueueSnapshot(
            activeQueuePos = obj.optInt("active_queue_pos", -1),
            items = RadioJsonParsers.parseTracksArray(obj.optJSONArray("queue"))
        )
    }

    // -------------------------------------------------------------------------
    // Authenticated Remote Controls (`can_control` gated on host)
    // -------------------------------------------------------------------------
    suspend fun controlPlayback(action: String, positionSec: Double? = null) = withContext(Dispatchers.IO) {
        val body = JSONObject().put("action", action)
        if (positionSec != null) body.put("position_sec", positionSec.coerceAtLeast(0.0))
        postControl("playback", body)
    }

    suspend fun controlModes(shuffle: Boolean? = null, repeatMode: String? = null) = withContext(Dispatchers.IO) {
        val body = JSONObject()
        if (shuffle != null) body.put("shuffle", shuffle)
        if (repeatMode != null) body.put("repeat_mode", repeatMode)
        postControl("modes", body)
    }

    suspend fun controlQueuePlayTrack(trackId: String) = withContext(Dispatchers.IO) {
        postControl("queue", JSONObject().put("action", "play_track").put("track_id", trackId))
    }

    suspend fun controlQueuePlayTracks(trackIds: List<String>) = withContext(Dispatchers.IO) {
        val arr = JSONArray()
        trackIds.forEach { arr.put(it) }
        postControl("queue", JSONObject().put("action", "play_tracks").put("track_ids", arr))
    }

    suspend fun controlQueueEnqueue(trackIds: List<String>, playNext: Boolean = false) = withContext(Dispatchers.IO) {
        val arr = JSONArray()
        trackIds.forEach { arr.put(it) }
        val act = if (playNext) "play_next" else "enqueue"
        postControl("queue", JSONObject().put("action", act).put("track_ids", arr))
    }

    suspend fun controlQueuePlayPlaylist(playlistId: Long) = withContext(Dispatchers.IO) {
        postControl("queue", JSONObject().put("action", "play_playlist").put("playlist_id", playlistId))
    }

    suspend fun controlQueueJump(index: Int) = withContext(Dispatchers.IO) {
        postControl("queue", JSONObject().put("action", "jump").put("index", index))
    }

    suspend fun controlQueueRemove(index: Int) = withContext(Dispatchers.IO) {
        postControl("queue", JSONObject().put("action", "remove").put("index", index))
    }

    suspend fun controlQueueRemoveIndices(indices: List<Int>) = withContext(Dispatchers.IO) {
        val arr = JSONArray()
        indices.forEach { arr.put(it) }
        postControl("queue", JSONObject().put("action", "remove_indices").put("indices", arr))
    }

    suspend fun controlQueueMove(from: Int, to: Int) = withContext(Dispatchers.IO) {
        postControl("queue", JSONObject().put("action", "move").put("from", from).put("to", to))
    }

    suspend fun controlQueueMoveIndices(indices: List<Int>, to: Int) = withContext(Dispatchers.IO) {
        val arr = JSONArray()
        indices.forEach { arr.put(it) }
        postControl("queue", JSONObject().put("action", "move_indices").put("indices", arr).put("to", to))
    }

    suspend fun controlQueueClear() = withContext(Dispatchers.IO) {
        postControl("queue", JSONObject().put("action", "clear"))
    }

    suspend fun controlAutoDj(
        enabled: Boolean? = null,
        sourceIdx: Int? = null,
        allowFx: Boolean? = null
    ) = withContext(Dispatchers.IO) {
        val body = JSONObject()
        if (enabled != null) body.put("enabled", enabled)
        if (sourceIdx != null) body.put("source_idx", sourceIdx.coerceIn(0, 2))
        if (allowFx != null) body.put("allow_fx", allowFx)
        postControl("autodj", body)
    }

    suspend fun controlMusicSquares(
        enabled: Boolean? = null,
        valence: Float? = null,
        arousal: Float? = null,
        sharpness: Float? = null
    ) = withContext(Dispatchers.IO) {
        val body = JSONObject()
        if (enabled != null) body.put("enabled", enabled)
        if (valence != null && arousal != null) {
            body.put("valence", valence.coerceIn(0f, 1f).toDouble())
            body.put("arousal", arousal.coerceIn(0f, 1f).toDouble())
        }
        if (sharpness != null) {
            body.put("sharpness", sharpness.coerceIn(0f, 1f).toDouble())
        }
        postControl("music-squares", body)
    }

    private fun postControl(subroute: String, body: JSONObject) {
        val req = requestBuilder(buildUrl("/radio/v1/control/$subroute"))
            .post(body.toString().toRequestBody(jsonMediaType))
            .build()
        executeJson(req)
    }

    // -------------------------------------------------------------------------
    // Live Server-Sent Events (`/radio/v1/events`)
    // -------------------------------------------------------------------------
    fun openSseStream(
        onState: (NowPlayingState) -> Unit,
        onConnected: () -> Unit,
        onError: (String) -> Unit
    ): EventSource {
        // Infinite read timeout for SSE while keeping short connect timeout
        val sseClient = httpClient.newBuilder()
            .readTimeout(0L, java.util.concurrent.TimeUnit.MILLISECONDS)
            .build()

        val req = requestBuilder(buildUrl("/radio/v1/events", mapOf("_" to System.currentTimeMillis().toString())))
            .header("Accept", "text/event-stream")
            .header("Cache-Control", "no-cache")
            .get()
            .build()

        val factory = EventSources.createFactory(sseClient)
        return factory.newEventSource(req, object : EventSourceListener() {
            override fun onOpen(eventSource: EventSource, response: Response) {
                onConnected()
            }

            override fun onEvent(eventSource: EventSource, id: String?, type: String?, data: String) {
                if (type == "state" || type.isNullOrBlank()) {
                    try {
                        val parsed = RadioJsonParsers.parseNowPlaying(JSONObject(data))
                        onState(parsed)
                    } catch (_: Exception) {
                        // Ignore malformed frames cleanly
                    }
                }
            }

            override fun onClosed(eventSource: EventSource) {
                onError("Stream closed")
            }

            override fun onFailure(eventSource: EventSource, t: Throwable?, response: Response?) {
                val msg = when {
                    response != null && response.code == 401 -> "Unauthorized (session expired or revoked)"
                    response != null -> "HTTP ${response.code}"
                    else -> t?.message ?: "Connection lost"
                }
                onError(msg)
            }
        })
    }

    fun buildDownloadRequest(trackId: String): Request =
        requestBuilder(buildUrl("/radio/v1/tracks/$trackId/download")).get().build()

    fun rawClient(): OkHttpClient = httpClient
}
