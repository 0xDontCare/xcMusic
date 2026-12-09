package com.xcmusic.companion.ui

import android.app.Application
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.Build
import android.util.LruCache
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.xcmusic.companion.BuildConfig
import com.xcmusic.companion.data.LibraryTracksPage
import java.io.ByteArrayOutputStream
import com.xcmusic.companion.data.NowPlayingState
import com.xcmusic.companion.data.PairingUriParser
import com.xcmusic.companion.data.ParsedPairingUri
import com.xcmusic.companion.data.ProfileStore
import com.xcmusic.companion.data.QueueSnapshot
import com.xcmusic.companion.data.RadioAlbumSummary
import com.xcmusic.companion.data.RadioApiClient
import com.xcmusic.companion.data.RadioApiException
import com.xcmusic.companion.data.RadioArtistSummary
import com.xcmusic.companion.data.RadioPlaylistSummary
import com.xcmusic.companion.data.RadioTrack
import com.xcmusic.companion.data.ServerProfile
import com.xcmusic.companion.data.ThemeMode
import com.xcmusic.companion.data.TrackDownloadItem
import com.xcmusic.companion.data.TrackDownloadManager
import com.xcmusic.companion.playback.PhoneAudioState
import com.xcmusic.companion.playback.PhoneAudioStatus
import com.xcmusic.companion.playback.RadioPlaybackService
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import okhttp3.sse.EventSource
import java.util.UUID

enum class ConnectionStatus {
    DISCONNECTED, CONNECTING, CONNECTED, RECONNECTING, UNAUTHORIZED, ERROR
}

enum class LibrarySubTab {
    TRACKS, ARTISTS, ALBUMS, PLAYLISTS
}

data class RadioUiState(
    val themeMode: ThemeMode = ThemeMode.DARK,
    val profiles: List<ServerProfile> = emptyList(),
    val activeProfile: ServerProfile? = null,
    val connectionStatus: ConnectionStatus = ConnectionStatus.DISCONNECTED,
    val connectionMessage: String = "",
    val hostAppVersion: String = "",
    val hostApiVersion: String = "",
    val apiCompatible: Boolean = true,
    val apiWarningMessage: String = "",
    val nowPlaying: NowPlayingState = NowPlayingState(),
    val displayElapsedSec: Double = 0.0,
    val currentArtwork: Bitmap? = null,
    val queue: QueueSnapshot = QueueSnapshot(-1, emptyList()),
    val queueLoading: Boolean = false,
    val libraryTab: LibrarySubTab = LibrarySubTab.TRACKS,
    val librarySearchDraft: String = "",
    val librarySearchCommitted: String = "",
    val libraryArtistFilter: String = "",
    val libraryAlbumFilter: String = "",
    val libraryTracks: LibraryTracksPage = LibraryTracksPage(0, 0, 100, emptyList()),
    val libraryArtists: List<RadioArtistSummary> = emptyList(),
    val libraryAlbums: List<RadioAlbumSummary> = emptyList(),
    val playlists: List<RadioPlaylistSummary> = emptyList(),
    val selectedPlaylistId: Long? = null,
    val selectedPlaylistName: String = "",
    val selectedPlaylistTracks: List<RadioTrack> = emptyList(),
    val libraryLoading: Boolean = false,
    val snackbarMessage: String = "",
    val pairingBusy: Boolean = false,
    val pairingError: String = "",
    val pendingDeepLinkPair: ParsedPairingUri? = null
)

class RadioViewModel(application: Application) : AndroidViewModel(application) {

    private val appCtx = application.applicationContext
    private val profileStore = ProfileStore(appCtx)
    private val downloadManager = TrackDownloadManager(appCtx, viewModelScope)

    private val _uiState = MutableStateFlow(RadioUiState())
    val uiState: StateFlow<RadioUiState> = _uiState.asStateFlow()

    val phoneAudioState: StateFlow<PhoneAudioState> = RadioPlaybackService.audioState
    val downloads: StateFlow<List<TrackDownloadItem>> = downloadManager.downloads

    private var apiClient: RadioApiClient? = null
    private var sseSource: EventSource? = null
    private var sseReconnectJob: Job? = null
    private var progressTickerJob: Job? = null
    private var musicSquareDebounceJob: Job? = null

    private var lastArtworkTrackKey: String = ""
    private var lastArtworkNotifBytes: ByteArray? = null
    private val artworkCache = object : LruCache<String, Bitmap>(24) {}
    private val notifArtworkBytesCache = object : LruCache<String, ByteArray>(24) {}

    init {
        val savedTheme = profileStore.loadThemeMode()
        val savedProfiles = profileStore.loadProfiles()
        val savedActiveId = profileStore.loadActiveProfileId()
        val active = savedProfiles.firstOrNull { it.id == savedActiveId } ?: savedProfiles.firstOrNull()

        _uiState.update {
            it.copy(
                themeMode = savedTheme,
                profiles = savedProfiles,
                activeProfile = active
            )
        }

        startProgressTicker()
        if (active != null) {
            connectToProfile(active)
        }
    }

    private fun startProgressTicker() {
        progressTickerJob?.cancel()
        progressTickerJob = viewModelScope.launch {
            while (isActive) {
                delay(500L)
                _uiState.update { st ->
                    if (st.nowPlaying.playbackStatus == "playing" && st.nowPlaying.durationSec > 0.0) {
                        st.copy(
                            displayElapsedSec = (st.displayElapsedSec + 0.5)
                                .coerceAtMost(st.nowPlaying.durationSec)
                        )
                    } else {
                        st
                    }
                }
            }
        }
    }

    fun setThemeMode(mode: ThemeMode) {
        profileStore.saveThemeMode(mode)
        _uiState.update { it.copy(themeMode = mode) }
    }

    fun clearSnackbar() {
        _uiState.update { it.copy(snackbarMessage = "") }
    }

    fun clearPairingError() {
        _uiState.update { it.copy(pairingError = "") }
    }

    fun handleIncomingPairingUri(rawUri: String) {
        val parsed = PairingUriParser.parse(rawUri) ?: return
        _uiState.update { it.copy(pendingDeepLinkPair = parsed) }
    }

    fun consumePendingDeepLinkPair() {
        _uiState.update { it.copy(pendingDeepLinkPair = null) }
    }

    // -------------------------------------------------------------------------
    // Pairing & Multi-Server Profile Management
    // -------------------------------------------------------------------------
    fun pairWithServer(
        rawUrl: String,
        pairingCode: String,
        certFingerprint: String = "",
        deviceName: String = defaultDeviceName(),
        onSuccess: () -> Unit = {}
    ) {
        val normUrl = PairingUriParser.normalizeBaseUrl(rawUrl)
        val normCode = PairingUriParser.normalizePairingCode(pairingCode)
        val normFp = PairingUriParser.normalizeFingerprint(certFingerprint)

        if (normUrl.isEmpty()) {
            _uiState.update { it.copy(pairingError = "Enter a valid server URL (e.g. http://192.168.1.42:42880)") }
            return
        }
        if (normCode.filter { it.isLetterOrDigit() }.length < 6) {
            _uiState.update { it.copy(pairingError = "Enter the 8-character pairing code from xcMusic.") }
            return
        }

        viewModelScope.launch {
            _uiState.update { it.copy(pairingBusy = true, pairingError = "") }
            try {
                val tempClient = RadioApiClient(baseUrl = normUrl, certFingerprint = normFp)
                val pairRes = tempClient.pair(normCode, deviceName)
                val newProfile = ServerProfile(
                    id = UUID.randomUUID().toString(),
                    baseUrl = normUrl,
                    stationName = pairRes.stationName,
                    certFingerprint = normFp,
                    token = pairRes.token,
                    username = pairRes.user.username,
                    canControl = pairRes.user.canControl,
                    canDownload = pairRes.user.canDownload,
                    isGuestListenOnly = false,
                    sessionId = pairRes.sessionId
                )
                upsertAndActivateProfile(newProfile)
                _uiState.update {
                    it.copy(
                        pairingBusy = false,
                        pairingError = "",
                        snackbarMessage = "Paired with ${newProfile.stationName} as ${newProfile.username}"
                    )
                }
                onSuccess()
            } catch (e: Exception) {
                _uiState.update {
                    it.copy(
                        pairingBusy = false,
                        pairingError = e.message ?: "Pairing failed"
                    )
                }
            }
        }
    }

    fun connectGuestListenOnly(
        rawUrl: String,
        certFingerprint: String = "",
        onSuccess: () -> Unit = {}
    ) {
        val normUrl = PairingUriParser.normalizeBaseUrl(rawUrl)
        val normFp = PairingUriParser.normalizeFingerprint(certFingerprint)
        if (normUrl.isEmpty()) {
            _uiState.update { it.copy(pairingError = "Enter a valid server URL (e.g. http://192.168.1.42:42880)") }
            return
        }

        viewModelScope.launch {
            _uiState.update { it.copy(pairingBusy = true, pairingError = "") }
            try {
                val tempClient = RadioApiClient(baseUrl = normUrl, certFingerprint = normFp)
                val info = tempClient.getInfo()
                if (!info.publicStream) {
                    _uiState.update {
                        it.copy(
                            pairingBusy = false,
                            pairingError = "This station is Private — please pair with a one-time code or QR."
                        )
                    }
                    return@launch
                }
                val newProfile = ServerProfile(
                    id = UUID.randomUUID().toString(),
                    baseUrl = normUrl,
                    stationName = info.stationName,
                    certFingerprint = normFp.ifEmpty { info.certFingerprint },
                    token = "",
                    username = "Guest",
                    canControl = false,
                    canDownload = false,
                    isGuestListenOnly = true
                )
                upsertAndActivateProfile(newProfile)
                _uiState.update {
                    it.copy(
                        pairingBusy = false,
                        pairingError = "",
                        snackbarMessage = "Connected to ${newProfile.stationName} (Listen-Only)"
                    )
                }
                onSuccess()
            } catch (e: Exception) {
                _uiState.update {
                    it.copy(
                        pairingBusy = false,
                        pairingError = e.message ?: "Could not reach server"
                    )
                }
            }
        }
    }

    private fun upsertAndActivateProfile(profile: ServerProfile) {
        val updated = _uiState.value.profiles.filterNot {
            it.baseUrl.equals(profile.baseUrl, ignoreCase = true) &&
                it.username.equals(profile.username, ignoreCase = true)
        } + profile
        profileStore.saveProfiles(updated)
        profileStore.saveActiveProfileId(profile.id)
        _uiState.update { it.copy(profiles = updated, activeProfile = profile) }
        connectToProfile(profile)
    }

    fun selectProfile(profileId: String) {
        val target = _uiState.value.profiles.firstOrNull { it.id == profileId } ?: return
        if (_uiState.value.activeProfile?.id == target.id &&
            _uiState.value.connectionStatus == ConnectionStatus.CONNECTED
        ) {
            return
        }
        profileStore.saveActiveProfileId(target.id)
        if (phoneAudioState.value.status != PhoneAudioStatus.STOPPED &&
            phoneAudioState.value.activeProfileId != target.id
        ) {
            RadioPlaybackService.stopListening(appCtx)
        }
        _uiState.update {
            it.copy(
                activeProfile = target,
                nowPlaying = NowPlayingState(stationName = target.stationName),
                displayElapsedSec = 0.0,
                currentArtwork = null,
                queue = QueueSnapshot(-1, emptyList()),
                libraryTracks = LibraryTracksPage(0, 0, 100, emptyList()),
                libraryArtists = emptyList(),
                libraryAlbums = emptyList(),
                playlists = emptyList(),
                selectedPlaylistId = null,
                selectedPlaylistTracks = emptyList()
            )
        }
        lastArtworkTrackKey = ""
        lastArtworkNotifBytes = null
        connectToProfile(target)
    }

    fun removeProfile(profileId: String, revokeOnHost: Boolean = true) {
        val target = _uiState.value.profiles.firstOrNull { it.id == profileId } ?: return
        viewModelScope.launch {
            if (revokeOnHost && target.isAuthenticated) {
                try {
                    RadioApiClient(target.baseUrl, target.token, target.certFingerprint).logout()
                } catch (_: Exception) {
                }
            }
            val remaining = _uiState.value.profiles.filterNot { it.id == profileId }
            profileStore.saveProfiles(remaining)
            val wasActive = _uiState.value.activeProfile?.id == profileId
            if (wasActive) {
                RadioPlaybackService.stopListening(appCtx)
                disconnectActiveClient()
                val next = remaining.firstOrNull()
                profileStore.saveActiveProfileId(next?.id)
                _uiState.update {
                    it.copy(
                        profiles = remaining,
                        activeProfile = next,
                        connectionStatus = ConnectionStatus.DISCONNECTED,
                        nowPlaying = NowPlayingState(),
                        currentArtwork = null,
                        queue = QueueSnapshot(-1, emptyList()),
                        snackbarMessage = "Removed ${target.stationName}"
                    )
                }
                if (next != null) {
                    connectToProfile(next)
                }
            } else {
                _uiState.update {
                    it.copy(profiles = remaining, snackbarMessage = "Removed ${target.stationName}")
                }
            }
        }
    }

    private fun disconnectActiveClient() {
        sseReconnectJob?.cancel()
        sseReconnectJob = null
        sseSource?.cancel()
        sseSource = null
        apiClient = null
    }

    fun reconnectActiveProfile() {
        val active = _uiState.value.activeProfile ?: return
        connectToProfile(active)
    }

    private fun connectToProfile(profile: ServerProfile) {
        disconnectActiveClient()
        val client = RadioApiClient(
            baseUrl = profile.baseUrl,
            token = profile.token,
            certFingerprint = profile.certFingerprint
        )
        apiClient = client
        _uiState.update {
            it.copy(
                connectionStatus = ConnectionStatus.CONNECTING,
                connectionMessage = "Connecting to ${profile.baseUrl}..."
            )
        }

        viewModelScope.launch {
            try {
                // Refresh live user permissions if authenticated
                var updatedProfile = profile
                if (profile.isAuthenticated) {
                    val (sessId, user) = client.getAuthMe()
                    updatedProfile = profile.copy(
                        sessionId = sessId,
                        username = user.username.ifBlank { profile.username },
                        canControl = user.canControl,
                        canDownload = user.canDownload
                    )
                }
                val info = client.getInfo()
                val compatible = (info.apiMajor == BuildConfig.TARGET_API_MAJOR)
                val apiWarn = if (!compatible) {
                    "Host Radio API v${info.apiVersion} differs from Companion target API v${BuildConfig.TARGET_API_VERSION}"
                } else {
                    ""
                }
                updatedProfile = updatedProfile.copy(
                    stationName = info.stationName.ifBlank { updatedProfile.stationName }
                )
                if (updatedProfile != profile) {
                    val merged = _uiState.value.profiles.map {
                        if (it.id == updatedProfile.id) updatedProfile else it
                    }
                    profileStore.saveProfiles(merged)
                    _uiState.update { it.copy(profiles = merged, activeProfile = updatedProfile) }
                }

                val np = client.getNowPlaying()
                applyNowPlaying(np)
                _uiState.update {
                    it.copy(
                        connectionStatus = ConnectionStatus.CONNECTED,
                        connectionMessage = "Connected",
                        hostAppVersion = info.version,
                        hostApiVersion = info.apiVersion,
                        apiCompatible = compatible,
                        apiWarningMessage = apiWarn,
                        snackbarMessage = if (apiWarn.isNotBlank()) apiWarn else it.snackbarMessage
                    )
                }

                openSseWithRetry(client, updatedProfile.id)
                if (updatedProfile.isAuthenticated) {
                    refreshQueue()
                    refreshLibraryCurrentTab()
                }
            } catch (e: RadioApiException) {
                val st = if (e.statusCode == 401) ConnectionStatus.UNAUTHORIZED else ConnectionStatus.ERROR
                _uiState.update {
                    it.copy(
                        connectionStatus = st,
                        connectionMessage = e.message
                    )
                }
            } catch (e: Exception) {
                _uiState.update {
                    it.copy(
                        connectionStatus = ConnectionStatus.RECONNECTING,
                        connectionMessage = e.message ?: "Host unreachable"
                    )
                }
                scheduleSseReconnect(client, profile.id, 3000L)
            }
        }
    }

    private fun openSseWithRetry(client: RadioApiClient, profileId: String) {
        sseSource?.cancel()
        sseSource = client.openSseStream(
            onState = { np ->
                if (_uiState.value.activeProfile?.id != profileId) return@openSseStream
                viewModelScope.launch {
                    val prevQueueLen = _uiState.value.nowPlaying.queueLength
                    val prevQueuePos = _uiState.value.nowPlaying.activeQueuePos
                    val prevTrackId = _uiState.value.nowPlaying.track?.trackId
                    applyNowPlaying(np)
                    if (_uiState.value.activeProfile?.isAuthenticated == true &&
                        (np.queueLength != prevQueueLen ||
                            np.activeQueuePos != prevQueuePos ||
                            np.track?.trackId != prevTrackId)
                    ) {
                        refreshQueue()
                    }
                }
            },
            onConnected = {
                if (_uiState.value.activeProfile?.id != profileId) return@openSseStream
                _uiState.update {
                    it.copy(connectionStatus = ConnectionStatus.CONNECTED, connectionMessage = "Live SSE connected")
                }
            },
            onError = { errMsg ->
                if (_uiState.value.activeProfile?.id != profileId) return@openSseStream
                val isAuth = errMsg.contains("Unauthorized", ignoreCase = true)
                _uiState.update {
                    it.copy(
                        connectionStatus = if (isAuth) ConnectionStatus.UNAUTHORIZED else ConnectionStatus.RECONNECTING,
                        connectionMessage = errMsg
                    )
                }
                if (!isAuth) {
                    scheduleSseReconnect(client, profileId, 2500L)
                }
            }
        )
    }

    private fun scheduleSseReconnect(client: RadioApiClient, profileId: String, delayMs: Long) {
        sseReconnectJob?.cancel()
        sseReconnectJob = viewModelScope.launch {
            delay(delayMs)
            if (_uiState.value.activeProfile?.id != profileId || apiClient !== client) return@launch
            try {
                val np = client.getNowPlaying()
                applyNowPlaying(np)
                openSseWithRetry(client, profileId)
            } catch (e: RadioApiException) {
                if (e.statusCode == 401) {
                    _uiState.update {
                        it.copy(
                            connectionStatus = ConnectionStatus.UNAUTHORIZED,
                            connectionMessage = e.message
                        )
                    }
                } else {
                    scheduleSseReconnect(client, profileId, 4000L)
                }
            } catch (_: Exception) {
                scheduleSseReconnect(client, profileId, 4000L)
            }
        }
    }

    private fun applyNowPlaying(np: NowPlayingState) {
        _uiState.update {
            it.copy(
                nowPlaying = np,
                displayElapsedSec = np.elapsedSec
            )
        }
        val track = np.track
        val artKey = "${_uiState.value.activeProfile?.id}:${track?.trackId ?: "none"}"
        if (artKey != lastArtworkTrackKey) {
            lastArtworkTrackKey = artKey
            if (track == null || track.trackId == "0") {
                lastArtworkNotifBytes = null
                _uiState.update { it.copy(currentArtwork = null) }
            } else {
                val cached = artworkCache.get(artKey)
                if (cached != null) {
                    lastArtworkNotifBytes = notifArtworkBytesCache.get(artKey)
                    _uiState.update { it.copy(currentArtwork = cached) }
                } else {
                    lastArtworkNotifBytes = null
                    loadCurrentArtworkAsync(artKey, track, np.stationName)
                }
            }
        }
        RadioPlaybackService.updateNowPlayingMetadata(
            title = track?.displayTitle ?: np.stationName,
            artist = track?.displayArtist ?: "Live Ogg/Opus ${np.bitrateKbps} kbps",
            album = track?.album.orEmpty(),
            stationName = np.stationName,
            artBytes = lastArtworkNotifBytes
        )
    }

    private fun encodeNotificationArtwork(bmp: Bitmap): ByteArray? = try {
        val maxDim = 512
        val scaled = if (bmp.width > maxDim || bmp.height > maxDim) {
            val scale = maxDim.toFloat() / maxOf(bmp.width, bmp.height).toFloat()
            val w = (bmp.width * scale).toInt().coerceAtLeast(1)
            val h = (bmp.height * scale).toInt().coerceAtLeast(1)
            Bitmap.createScaledBitmap(bmp, w, h, true)
        } else {
            bmp
        }
        val baos = ByteArrayOutputStream()
        scaled.compress(Bitmap.CompressFormat.JPEG, 85, baos)
        if (scaled !== bmp) scaled.recycle()
        baos.toByteArray()
    } catch (_: Exception) {
        null
    }

    private fun loadCurrentArtworkAsync(artKey: String, track: RadioTrack, stationName: String) {
        val client = apiClient ?: return
        viewModelScope.launch {
            val bytes = client.fetchArtworkBytes("current")
            if (artKey != lastArtworkTrackKey) return@launch
            if (bytes != null && bytes.isNotEmpty()) {
                val decoded = withContext(Dispatchers.Default) {
                    val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
                    val notifBytes = bmp?.let { encodeNotificationArtwork(it) }
                    bmp to notifBytes
                }
                val bmp = decoded.first
                val notifBytes = decoded.second
                if (bmp != null) {
                    artworkCache.put(artKey, bmp)
                    if (notifBytes != null) {
                        notifArtworkBytesCache.put(artKey, notifBytes)
                    }
                    lastArtworkNotifBytes = notifBytes
                    _uiState.update { it.copy(currentArtwork = bmp) }
                    RadioPlaybackService.updateNowPlayingMetadata(
                        title = track.displayTitle,
                        artist = track.displayArtist,
                        album = track.album,
                        stationName = stationName,
                        artBytes = notifBytes
                    )
                    return@launch
                }
            }
            lastArtworkNotifBytes = null
            _uiState.update { it.copy(currentArtwork = null) }
            RadioPlaybackService.updateNowPlayingMetadata(
                title = track.displayTitle,
                artist = track.displayArtist,
                album = track.album,
                stationName = stationName,
                artBytes = null
            )
        }
    }

    // -------------------------------------------------------------------------
    // Local Phone Audio Stream Controls (Distinct from Host PC Playback!)
    // -------------------------------------------------------------------------
    fun startPhoneListening() {
        val p = _uiState.value.activeProfile ?: return
        val np = _uiState.value.nowPlaying
        RadioPlaybackService.startListening(
            context = appCtx,
            profileId = p.id,
            baseUrl = p.baseUrl,
            token = p.token,
            certFingerprint = p.certFingerprint,
            title = np.track?.displayTitle ?: np.stationName,
            artist = np.track?.displayArtist ?: "Live Ogg/Opus ${np.bitrateKbps} kbps",
            album = np.track?.album.orEmpty(),
            stationName = np.stationName,
            artBytes = lastArtworkNotifBytes
        )
    }

    fun stopPhoneListening() {
        RadioPlaybackService.stopListening(appCtx)
    }

    fun togglePhoneListening() {
        if (phoneAudioState.value.status == PhoneAudioStatus.STOPPED ||
            phoneAudioState.value.status == PhoneAudioStatus.ERROR
        ) {
            startPhoneListening()
        } else {
            stopPhoneListening()
        }
    }

    fun rejoinPhoneLiveEdge() {
        startPhoneListening()
    }

    // -------------------------------------------------------------------------
    // Host PC Remote Controls (`Can Control` gated on host)
    // -------------------------------------------------------------------------
    private fun runHostControl(successHint: String? = null, block: suspend (RadioApiClient) -> Unit) {
        val client = apiClient ?: return
        val prof = _uiState.value.activeProfile
        if (prof == null || !prof.isAuthenticated) {
            _uiState.update { it.copy(snackbarMessage = "Pair a user account to control host playback.") }
            return
        }
        if (!prof.canControl) {
            _uiState.update { it.copy(snackbarMessage = "Your account ('${prof.username}') is listen-only.") }
            return
        }
        viewModelScope.launch {
            try {
                block(client)
                if (!successHint.isNullOrBlank()) {
                    _uiState.update { it.copy(snackbarMessage = successHint) }
                }
            } catch (e: Exception) {
                _uiState.update { it.copy(snackbarMessage = e.message ?: "Remote command failed") }
            }
        }
    }

    fun hostPlaybackAction(action: String) = runHostControl { it.controlPlayback(action) }

    fun hostSeek(positionSec: Double) {
        _uiState.update { it.copy(displayElapsedSec = positionSec.coerceAtLeast(0.0)) }
        runHostControl { it.controlPlayback("seek", positionSec) }
    }

    fun hostToggleShuffle() {
        val next = !_uiState.value.nowPlaying.shuffle
        runHostControl { it.controlModes(shuffle = next) }
    }

    fun hostCycleRepeat() {
        val next = when (_uiState.value.nowPlaying.repeatMode) {
            "off" -> "all"
            "all" -> "one"
            else -> "off"
        }
        runHostControl { it.controlModes(repeatMode = next) }
    }

    fun hostPlayTrack(track: RadioTrack) =
        runHostControl("Playing '${track.displayTitle}' on host") {
            it.controlQueuePlayTrack(track.trackId)
        }

    fun hostPlayTracks(tracks: List<RadioTrack>) {
        if (tracks.isEmpty()) return
        val ids = tracks.map { it.trackId }
        val msg = if (ids.size == 1) "Playing '${tracks.first().displayTitle}' on host"
        else "Playing ${ids.size} tracks on host"
        runHostControl(msg) {
            it.controlQueuePlayTracks(ids)
            refreshQueue()
        }
    }

    fun hostEnqueueTrack(track: RadioTrack, playNext: Boolean = false) =
        runHostControl(if (playNext) "Queued next: ${track.displayTitle}" else "Added to queue: ${track.displayTitle}") {
            it.controlQueueEnqueue(listOf(track.trackId), playNext = playNext)
        }

    fun hostEnqueueTracks(tracks: List<RadioTrack>, playNext: Boolean = false) {
        if (tracks.isEmpty()) return
        val ids = tracks.map { it.trackId }
        val label = if (playNext) "Queued ${ids.size} track(s) next" else "Added ${ids.size} track(s) to queue"
        runHostControl(label) {
            it.controlQueueEnqueue(ids, playNext = playNext)
            refreshQueue()
        }
    }

    fun hostPlayPlaylist(playlist: RadioPlaylistSummary) =
        runHostControl("Playing playlist '${playlist.name}' on host") {
            it.controlQueuePlayPlaylist(playlist.playlistId)
        }

    fun hostQueueJump(index: Int) = runHostControl { it.controlQueueJump(index) }

    fun hostQueueRemove(index: Int) = runHostControl {
        it.controlQueueRemove(index)
        refreshQueue()
    }

    fun hostQueueRemoveIndices(indices: List<Int>) {
        val uniq = indices.distinct().sorted()
        if (uniq.isEmpty()) return
        runHostControl("Removed ${uniq.size} track(s) from queue") {
            it.controlQueueRemoveIndices(uniq)
            refreshQueue()
        }
    }

    fun hostQueueMove(from: Int, to: Int) {
        if (from == to) return
        // Optimistic local reorder so drag-and-drop feels instantaneous before SSE confirms
        _uiState.update { st ->
            val list = st.queue.items.toMutableList()
            if (from in list.indices && to in list.indices) {
                val item = list.removeAt(from)
                list.add(to, item)
                val oldActive = st.queue.activeQueuePos
                val newActive = when {
                    oldActive == from -> to
                    from < oldActive && to >= oldActive -> oldActive - 1
                    from > oldActive && to <= oldActive -> oldActive + 1
                    else -> oldActive
                }
                st.copy(queue = QueueSnapshot(newActive, list))
            } else {
                st
            }
        }
        runHostControl {
            it.controlQueueMove(from, to)
            refreshQueue()
        }
    }

    fun hostQueueMoveIndices(indices: List<Int>, to: Int) {
        val uniq = indices.distinct().sorted()
        if (uniq.isEmpty()) return
        // Optimistic block reorder matching server semantics
        _uiState.update { st ->
            val items = st.queue.items
            val n = items.size
            val selSet = uniq.filter { it in 0 until n }.toSet()
            if (selSet.isEmpty() || selSet.size >= n) return@update st
            val sel = items.mapIndexedNotNull { i, t -> if (i in selSet) (t to i) else null }
            val other = items.mapIndexedNotNull { i, t -> if (i !in selSet) (t to i) else null }
            val insertAt = to.coerceIn(0, other.size)
            val reordered = ArrayList<RadioTrack>(n)
            var newActive = st.queue.activeQueuePos
            fun emit(pair: Pair<RadioTrack, Int>) {
                if (pair.second == st.queue.activeQueuePos) newActive = reordered.size
                reordered.add(pair.first)
            }
            for (i in 0 until insertAt) emit(other[i])
            sel.forEach(::emit)
            for (i in insertAt until other.size) emit(other[i])
            st.copy(queue = QueueSnapshot(newActive, reordered))
        }
        runHostControl {
            it.controlQueueMoveIndices(uniq, to)
            refreshQueue()
        }
    }

    fun hostQueueClear() = runHostControl("Cleared host queue") {
        it.controlQueueClear()
        refreshQueue()
    }

    fun hostSetAutoDjEnabled(enabled: Boolean) = runHostControl {
        it.controlAutoDj(enabled = enabled)
    }

    fun hostSetAutoDjSource(sourceIdx: Int) = runHostControl {
        it.controlAutoDj(sourceIdx = sourceIdx)
    }

    fun hostSetAutoDjAllowFx(allowFx: Boolean) = runHostControl {
        it.controlAutoDj(allowFx = allowFx)
    }

    fun hostSetMusicSquareEnabled(enabled: Boolean) = runHostControl {
        it.controlMusicSquares(enabled = enabled)
    }

    fun hostUpdateMusicSquare(valence: Float, arousal: Float, sharpness: Float, immediate: Boolean = false) {
        val v = valence.coerceIn(0f, 1f)
        val a = arousal.coerceIn(0f, 1f)
        val s = sharpness.coerceIn(0f, 1f)
        _uiState.update {
            it.copy(
                nowPlaying = it.nowPlaying.copy(
                    musicSquareValence = v,
                    musicSquareArousal = a,
                    musicSquareSharpness = s
                )
            )
        }
        musicSquareDebounceJob?.cancel()
        musicSquareDebounceJob = viewModelScope.launch {
            if (!immediate) delay(90L)
            val client = apiClient ?: return@launch
            val prof = _uiState.value.activeProfile ?: return@launch
            if (!prof.isAuthenticated || !prof.canControl) return@launch
            try {
                client.controlMusicSquares(
                    enabled = _uiState.value.nowPlaying.musicSquareEnabled,
                    valence = v,
                    arousal = a,
                    sharpness = s
                )
            } catch (e: Exception) {
                _uiState.update { it.copy(snackbarMessage = e.message ?: "Music Squares update failed") }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Read-Only Federated Queue & Library Browsing
    // -------------------------------------------------------------------------
    fun refreshQueue() {
        val client = apiClient ?: return
        if (_uiState.value.activeProfile?.isAuthenticated != true) return
        viewModelScope.launch {
            _uiState.update { it.copy(queueLoading = true) }
            try {
                val q = client.getQueue()
                _uiState.update { it.copy(queue = q, queueLoading = false) }
            } catch (_: Exception) {
                _uiState.update { it.copy(queueLoading = false) }
            }
        }
    }

    fun setLibraryTab(tab: LibrarySubTab) {
        _uiState.update { it.copy(libraryTab = tab, selectedPlaylistId = null) }
        refreshLibraryCurrentTab()
    }

    fun updateLibrarySearchDraft(draft: String) {
        _uiState.update { it.copy(librarySearchDraft = draft) }
    }

    fun commitLibrarySearch() {
        val q = _uiState.value.librarySearchDraft.trim()
        _uiState.update {
            it.copy(
                libraryTab = LibrarySubTab.TRACKS,
                librarySearchCommitted = q,
                libraryArtistFilter = "",
                libraryAlbumFilter = ""
            )
        }
        loadLibraryTracks(offset = 0)
    }

    fun clearLibraryFilters() {
        _uiState.update {
            it.copy(
                librarySearchDraft = "",
                librarySearchCommitted = "",
                libraryArtistFilter = "",
                libraryAlbumFilter = ""
            )
        }
        loadLibraryTracks(offset = 0)
    }

    fun drillDownArtist(artist: String) {
        _uiState.update {
            it.copy(
                libraryTab = LibrarySubTab.TRACKS,
                libraryArtistFilter = artist,
                libraryAlbumFilter = ""
            )
        }
        loadLibraryTracks(offset = 0)
    }

    fun drillDownAlbum(album: String, artist: String) {
        _uiState.update {
            it.copy(
                libraryTab = LibrarySubTab.TRACKS,
                libraryArtistFilter = artist,
                libraryAlbumFilter = album
            )
        }
        loadLibraryTracks(offset = 0)
    }

    fun openPlaylist(playlist: RadioPlaylistSummary) {
        val client = apiClient ?: return
        viewModelScope.launch {
            _uiState.update {
                it.copy(
                    selectedPlaylistId = playlist.playlistId,
                    selectedPlaylistName = playlist.name,
                    libraryLoading = true
                )
            }
            try {
                val tracks = client.getPlaylistTracks(playlist.playlistId)
                _uiState.update { it.copy(selectedPlaylistTracks = tracks, libraryLoading = false) }
            } catch (e: Exception) {
                _uiState.update {
                    it.copy(libraryLoading = false, snackbarMessage = e.message ?: "Failed to load playlist")
                }
            }
        }
    }

    fun closePlaylistDetail() {
        _uiState.update { it.copy(selectedPlaylistId = null, selectedPlaylistTracks = emptyList()) }
    }

    fun refreshLibraryCurrentTab() {
        val client = apiClient ?: return
        if (_uiState.value.activeProfile?.isAuthenticated != true) return
        when (_uiState.value.libraryTab) {
            LibrarySubTab.TRACKS -> loadLibraryTracks(offset = 0)
            LibrarySubTab.ARTISTS -> viewModelScope.launch {
                _uiState.update { it.copy(libraryLoading = true) }
                try {
                    val artists = client.getLibraryArtists()
                    _uiState.update { it.copy(libraryArtists = artists, libraryLoading = false) }
                } catch (e: Exception) {
                    _uiState.update { it.copy(libraryLoading = false, snackbarMessage = e.message ?: "Error loading artists") }
                }
            }
            LibrarySubTab.ALBUMS -> viewModelScope.launch {
                _uiState.update { it.copy(libraryLoading = true) }
                try {
                    val albums = client.getLibraryAlbums()
                    _uiState.update { it.copy(libraryAlbums = albums, libraryLoading = false) }
                } catch (e: Exception) {
                    _uiState.update { it.copy(libraryLoading = false, snackbarMessage = e.message ?: "Error loading albums") }
                }
            }
            LibrarySubTab.PLAYLISTS -> viewModelScope.launch {
                _uiState.update { it.copy(libraryLoading = true) }
                try {
                    val pls = client.getPlaylists()
                    _uiState.update { it.copy(playlists = pls, libraryLoading = false) }
                } catch (e: Exception) {
                    _uiState.update { it.copy(libraryLoading = false, snackbarMessage = e.message ?: "Error loading playlists") }
                }
            }
        }
    }

    fun loadLibraryTracks(offset: Int = 0, append: Boolean = false) {
        val client = apiClient ?: return
        if (_uiState.value.activeProfile?.isAuthenticated != true) return
        val st = _uiState.value
        viewModelScope.launch {
            _uiState.update { it.copy(libraryLoading = true) }
            try {
                val page = client.getLibraryTracks(
                    query = st.librarySearchCommitted,
                    artist = st.libraryArtistFilter,
                    album = st.libraryAlbumFilter,
                    offset = offset,
                    limit = 100
                )
                val mergedTracks = if (append) st.libraryTracks.tracks + page.tracks else page.tracks
                _uiState.update {
                    it.copy(
                        libraryTracks = page.copy(tracks = mergedTracks),
                        libraryLoading = false
                    )
                }
            } catch (e: Exception) {
                _uiState.update {
                    it.copy(libraryLoading = false, snackbarMessage = e.message ?: "Failed to load tracks")
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Opt-In Track Downloads to public Music/xcMusic/
    // -------------------------------------------------------------------------
    fun downloadTrack(track: RadioTrack) {
        val client = apiClient ?: return
        val prof = _uiState.value.activeProfile
        if (prof == null || !prof.canDownload || !track.canDownload) {
            _uiState.update {
                it.copy(snackbarMessage = "Download permission is disabled for this user or track.")
            }
            return
        }
        downloadManager.enqueueDownload(client, track)
        _uiState.update {
            it.copy(snackbarMessage = "Downloading '${track.displayTitle}' to Music/xcMusic/...")
        }
    }

    fun downloadTracks(tracks: List<RadioTrack>) {
        val client = apiClient ?: return
        val prof = _uiState.value.activeProfile
        if (prof == null || !prof.canDownload) {
            _uiState.update {
                it.copy(snackbarMessage = "Download permission is disabled for your user account.")
            }
            return
        }
        val allowed = tracks.filter { it.canDownload }
        if (allowed.isEmpty()) {
            _uiState.update {
                it.copy(snackbarMessage = "None of the selected tracks are available for download.")
            }
            return
        }
        allowed.forEach { downloadManager.enqueueDownload(client, it) }
        _uiState.update {
            it.copy(snackbarMessage = "Queued ${allowed.size} track(s) for download to Music/xcMusic/...")
        }
    }

    fun cancelDownload(downloadId: String) = downloadManager.cancelDownload(downloadId)

    fun clearFinishedDownloads() = downloadManager.clearFinished()

    override fun onCleared() {
        disconnectActiveClient()
        progressTickerJob?.cancel()
        super.onCleared()
    }

    companion object {
        fun defaultDeviceName(): String {
            val mfg = Build.MANUFACTURER.orEmpty().trim()
            val model = Build.MODEL.orEmpty().trim()
            return when {
                model.isBlank() -> "Android Companion"
                model.startsWith(mfg, ignoreCase = true) -> model
                else -> "$mfg $model".trim()
            }.take(48)
        }
    }
}
