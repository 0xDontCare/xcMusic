package com.xcmusic.companion.playback

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import androidx.annotation.OptIn
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.media3.common.AudioAttributes
import androidx.media3.common.C
import androidx.media3.common.FlagSet
import androidx.media3.common.ForwardingPlayer
import androidx.media3.common.MediaItem
import androidx.media3.common.MediaMetadata
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.okhttp.OkHttpDataSource
import androidx.media3.exoplayer.DefaultLoadControl
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory
import androidx.media3.session.DefaultMediaNotificationProvider
import androidx.media3.session.MediaSession
import androidx.media3.session.MediaSessionService
import com.xcmusic.companion.MainActivity
import com.xcmusic.companion.R
import com.xcmusic.companion.data.PinningOkHttpFactory
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.util.concurrent.CopyOnWriteArraySet
import java.util.concurrent.atomic.AtomicLong

enum class PhoneAudioStatus {
    STOPPED, CONNECTING, BUFFERING, PLAYING, RECONNECTING, ERROR
}

data class PhoneAudioState(
    val status: PhoneAudioStatus = PhoneAudioStatus.STOPPED,
    val activeProfileId: String = "",
    val streamUrl: String = "",
    val errorMessage: String = ""
)

/**
 * Wraps ExoPlayer so live SSE track metadata (title, artist, album, station, artwork) updates
 * the MediaSession, Android notification shade, and lock screen (including OneUI Now Bar)
 * instantaneously WITHOUT ever calling `exo.replaceMediaItem()` or disturbing the continuous
 * live Ogg/Opus audio pipeline.
 */
@OptIn(UnstableApi::class)
private class LiveMetadataForwardingPlayer(
    wrapped: Player,
    initialMetadata: MediaMetadata,
    private val onStopRequested: () -> Unit
) : ForwardingPlayer(wrapped) {

    @Volatile
    private var liveMeta: MediaMetadata = initialMetadata
    private val trackedListeners = CopyOnWriteArraySet<Player.Listener>()

    override fun addListener(listener: Player.Listener) {
        trackedListeners.add(listener)
        super.addListener(listener)
    }

    override fun removeListener(listener: Player.Listener) {
        trackedListeners.remove(listener)
        super.removeListener(listener)
    }

    override fun getMediaMetadata(): MediaMetadata = liveMeta

    override fun getPlaylistMetadata(): MediaMetadata = liveMeta

    override fun getCurrentMediaItem(): MediaItem? {
        val base = super.getCurrentMediaItem() ?: return null
        return base.buildUpon().setMediaMetadata(liveMeta).build()
    }

    override fun getAvailableCommands(): Player.Commands {
        // Expose play/pause/stop + metadata cleanly for live radio; omit seeking controls
        return super.getAvailableCommands().buildUpon()
            .remove(Player.COMMAND_SEEK_IN_CURRENT_MEDIA_ITEM)
            .remove(Player.COMMAND_SEEK_BACK)
            .remove(Player.COMMAND_SEEK_FORWARD)
            .remove(Player.COMMAND_SEEK_TO_NEXT)
            .remove(Player.COMMAND_SEEK_TO_PREVIOUS)
            .remove(Player.COMMAND_SEEK_TO_NEXT_MEDIA_ITEM)
            .remove(Player.COMMAND_SEEK_TO_PREVIOUS_MEDIA_ITEM)
            .build()
    }

    override fun pause() {
        // Pausing from lock screen / shade / headset cleanly disconnects live radio so stale audio never buffers
        onStopRequested()
    }

    override fun stop() {
        onStopRequested()
    }

    fun updateLiveMetadata(meta: MediaMetadata) {
        liveMeta = meta
        val events = Player.Events(
            FlagSet.Builder()
                .add(Player.EVENT_MEDIA_METADATA_CHANGED)
                .add(Player.EVENT_PLAYLIST_METADATA_CHANGED)
                .build()
        )
        for (l in trackedListeners) {
            try {
                l.onMediaMetadataChanged(meta)
                l.onPlaylistMetadataChanged(meta)
                l.onEvents(this, events)
            } catch (_: Exception) {
            }
        }
    }
}

/**
 * Foreground Media3 MediaSessionService playing the live continuous Ogg/Opus stream
 * (`/stream.ogg?continuous=1`) using OkHttpDataSource so QR-pinned self-signed TLS certificates
 * and Bearer auth tokens work identically to REST/SSE calls.
 *
 * - Strictly isolated from Host PC remote transport controls: pausing/stopping here only stops
 *   local listening on this phone and always rejoins the fresh live edge via cache-busted URLs.
 * - Registers its MediaSession via `addSession()` + immediate `startForeground()` so Android 12–16
 *   (including OneUI 9 lock screen & media shade) displays live track info & artwork reliably with
 *   zero `ForegroundServiceDidNotStartInTimeException` or `BackgroundServiceStartNotAllowedException`.
 */
@OptIn(UnstableApi::class)
class RadioPlaybackService : MediaSessionService() {

    private var player: ExoPlayer? = null
    private var livePlayer: LiveMetadataForwardingPlayer? = null
    private var mediaSession: MediaSession? = null
    private val mainHandler = Handler(Looper.getMainLooper())

    private var currentBaseUrl: String = ""
    private var currentToken: String = ""
    private var currentPin: String = ""
    private var currentProfileId: String = ""
    private var wantListening: Boolean = false
    private var activePinKey: String = "__uninitialized__"
    private var reconnectAttempt: Int = 0

    private val reconnectRunnable = Runnable {
        if (wantListening && currentBaseUrl.isNotBlank()) {
            tuneToLiveEdge(autoPlay = true)
        }
    }

    override fun onCreate() {
        super.onCreate()
        activeInstance = this
        ensureNotificationChannel()

        val notifProvider = DefaultMediaNotificationProvider.Builder(this)
            .setChannelId(CHANNEL_ID)
            .setChannelName(R.string.notification_channel_name)
            .setNotificationId(NOTIFICATION_ID)
            .build()
        notifProvider.setSmallIcon(R.drawable.ic_notification_radio)
        setMediaNotificationProvider(notifProvider)

        ensurePlayerForPin("")
    }

    private fun ensureNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val nm = getSystemService(Context.NOTIFICATION_SERVICE) as? NotificationManager ?: return
            if (nm.getNotificationChannel(CHANNEL_ID) == null) {
                val ch = NotificationChannel(
                    CHANNEL_ID,
                    getString(R.string.notification_channel_name),
                    NotificationManager.IMPORTANCE_LOW
                ).apply {
                    description = "Live Ogg/Opus radio playback controls and Now Playing metadata"
                    setShowBadge(false)
                    lockscreenVisibility = Notification.VISIBILITY_PUBLIC
                }
                nm.createNotificationChannel(ch)
            }
        }
    }

    private fun buildOpenAppPendingIntent(): PendingIntent =
        PendingIntent.getActivity(
            this,
            0,
            Intent(this, MainActivity::class.java).apply {
                flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            },
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

    private fun startForegroundBootstrapNotification() {
        val title = pendingTitle.ifBlank { "xcMusic Live Radio" }
        val subtitle = pendingArtist.ifBlank { pendingStation.ifBlank { "Connecting to live stream..." } }
        val notif = NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_notification_radio)
            .setContentTitle(title)
            .setContentText(subtitle)
            .setSubText(pendingStation.ifBlank { "xcMusic Radio" })
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
            .setCategory(NotificationCompat.CATEGORY_TRANSPORT)
            .setContentIntent(buildOpenAppPendingIntent())
            .build()

        val fgType = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
        } else {
            0
        }
        try {
            ServiceCompat.startForeground(this, NOTIFICATION_ID, notif, fgType)
        } catch (_: Exception) {
        }
    }

    private fun ensurePlayerForPin(certPin: String) {
        if (player != null && mediaSession != null && activePinKey == certPin) return
        activePinKey = certPin

        mediaSession?.let { oldSession ->
            try {
                removeSession(oldSession)
            } catch (_: Exception) {
            }
            oldSession.release()
        }
        mediaSession = null
        livePlayer = null
        player?.release()
        player = null

        val okHttp = PinningOkHttpFactory.createClient(
            pinnedSha256Hex = certPin,
            connectTimeoutSec = 10L,
            readTimeoutSec = 30L,
            writeTimeoutSec = 15L
        )
        val dataSourceFactory = OkHttpDataSource.Factory(okHttp)
            .setUserAgent("xcMusic-Android-Companion")
        val mediaSourceFactory = DefaultMediaSourceFactory(dataSourceFactory)

        // Tuned for low-latency continuous live Ogg/Opus radio (~350 ms initial start, smooth Wi-Fi jitter absorb)
        val loadControl = DefaultLoadControl.Builder()
            .setBufferDurationsMs(
                2_000,  // minBufferMs
                8_000,  // maxBufferMs
                350,    // bufferForPlaybackMs
                900     // bufferForPlaybackAfterRebufferMs
            )
            .build()

        val audioAttrs = AudioAttributes.Builder()
            .setUsage(C.USAGE_MEDIA)
            .setContentType(C.AUDIO_CONTENT_TYPE_MUSIC)
            .build()

        val exo = ExoPlayer.Builder(this)
            .setMediaSourceFactory(mediaSourceFactory)
            .setLoadControl(loadControl)
            .setAudioAttributes(audioAttrs, true)
            .setHandleAudioBecomingNoisy(true)
            .setWakeMode(C.WAKE_MODE_NETWORK)
            .build()

        exo.addListener(object : Player.Listener {
            override fun onPlaybackStateChanged(playbackState: Int) {
                when (playbackState) {
                    Player.STATE_BUFFERING -> {
                        if (wantListening) {
                            _audioState.value = _audioState.value.copy(
                                status = PhoneAudioStatus.BUFFERING,
                                errorMessage = ""
                            )
                            refreshMediaNotification()
                        }
                    }
                    Player.STATE_READY -> {
                        if (exo.playWhenReady && wantListening) {
                            reconnectAttempt = 0
                            _audioState.value = _audioState.value.copy(
                                status = PhoneAudioStatus.PLAYING,
                                errorMessage = ""
                            )
                            refreshMediaNotification()
                        }
                    }
                    Player.STATE_ENDED -> {
                        if (wantListening) {
                            scheduleReconnect("Stream restarted — rejoining live...")
                        } else {
                            _audioState.value = PhoneAudioState(status = PhoneAudioStatus.STOPPED)
                        }
                    }
                    Player.STATE_IDLE -> {
                        if (!wantListening) {
                            _audioState.value = PhoneAudioState(status = PhoneAudioStatus.STOPPED)
                        }
                    }
                }
            }

            override fun onIsPlayingChanged(isPlaying: Boolean) {
                if (isPlaying && wantListening) {
                    reconnectAttempt = 0
                    _audioState.value = _audioState.value.copy(
                        status = PhoneAudioStatus.PLAYING,
                        errorMessage = ""
                    )
                    refreshMediaNotification()
                }
            }

            override fun onPlayWhenReadyChanged(playWhenReady: Boolean, reason: Int) {
                // If user pauses via Bluetooth headset / audio focus loss / noisy unplug, disconnect immediately
                // so stale buffered radio audio never accumulates.
                if (!playWhenReady && wantListening &&
                    (reason == Player.PLAY_WHEN_READY_CHANGE_REASON_USER_REQUEST ||
                        reason == Player.PLAY_WHEN_READY_CHANGE_REASON_AUDIO_BECOMING_NOISY ||
                        reason == Player.PLAY_WHEN_READY_CHANGE_REASON_AUDIO_FOCUS_LOSS)
                ) {
                    stopListeningInternal()
                }
            }

            override fun onPlayerError(error: PlaybackException) {
                if (wantListening) {
                    scheduleReconnect(error.message ?: "Stream interrupted — reconnecting...")
                } else {
                    _audioState.value = PhoneAudioState(
                        status = PhoneAudioStatus.ERROR,
                        errorMessage = error.message ?: "Audio error"
                    )
                }
            }
        })

        val fwd = LiveMetadataForwardingPlayer(
            wrapped = exo,
            initialMetadata = buildMediaMetadata(),
            onStopRequested = { stopListeningInternal() }
        )
        val session = MediaSession.Builder(this, fwd)
            .setId("xcmusic_live_radio_${sessionSeq.incrementAndGet()}")
            .setSessionActivity(buildOpenAppPendingIntent())
            .build()

        player = exo
        livePlayer = fwd
        mediaSession = session
        // CRITICAL: Register session with MediaSessionService so MediaStyle notification & lock screen render!
        addSession(session)
    }

    override fun onGetSession(controllerInfo: MediaSession.ControllerInfo): MediaSession? = mediaSession

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        when (intent?.action) {
            ACTION_START_LISTEN -> {
                currentProfileId = intent.getStringExtra(EXTRA_PROFILE_ID).orEmpty()
                currentBaseUrl = intent.getStringExtra(EXTRA_BASE_URL).orEmpty()
                currentToken = intent.getStringExtra(EXTRA_TOKEN).orEmpty()
                currentPin = intent.getStringExtra(EXTRA_CERT_FP).orEmpty()
                wantListening = true
                reconnectAttempt = 0
                // Immediately satisfy Android 12–16 startForegroundService() contract (< 5 ms)
                startForegroundBootstrapNotification()
                ensurePlayerForPin(currentPin)
                livePlayer?.updateLiveMetadata(buildMediaMetadata())
                tuneToLiveEdge(autoPlay = true)
            }
            ACTION_STOP_LISTEN -> {
                stopListeningInternal()
            }
        }
        return START_NOT_STICKY
    }

    private fun buildCacheBustedStreamUrl(): String {
        val gen = streamSeq.incrementAndGet()
        val bust = "continuous=1&_=${System.currentTimeMillis()}-$gen"
        val base = "${currentBaseUrl.trimEnd('/')}/stream.ogg"
        return if (currentToken.isNotBlank()) {
            "$base?token=${Uri.encode(currentToken)}&$bust"
        } else {
            "$base?$bust"
        }
    }

    private fun buildMediaMetadata(): MediaMetadata {
        val title = pendingTitle.ifBlank { pendingStation.ifBlank { "xcMusic Live Radio" } }
        val artist = pendingArtist.ifBlank { "Live Ogg/Opus Stream" }
        val station = pendingStation.ifBlank { "xcMusic Radio" }
        val b = MediaMetadata.Builder()
            .setTitle(title)
            .setDisplayTitle(title)
            .setArtist(artist)
            .setSubtitle(artist)
            .setAlbumTitle(pendingAlbum.ifBlank { station })
            .setStation(station)
            .setIsBrowsable(false)
            .setIsPlayable(true)
        pendingArtBytes?.let { bytes ->
            if (bytes.isNotEmpty()) {
                b.setArtworkData(bytes, MediaMetadata.PICTURE_TYPE_FRONT_COVER)
            }
        }
        return b.build()
    }

    private fun tuneToLiveEdge(autoPlay: Boolean) {
        mainHandler.removeCallbacks(reconnectRunnable)
        val exo = player ?: return
        if (currentBaseUrl.isBlank()) return

        val url = buildCacheBustedStreamUrl()
        _audioState.value = PhoneAudioState(
            status = PhoneAudioStatus.CONNECTING,
            activeProfileId = currentProfileId,
            streamUrl = url,
            errorMessage = ""
        )

        val meta = buildMediaMetadata()
        val item = MediaItem.Builder()
            .setMediaId("xcmusic_live_stream")
            .setUri(url)
            .setMimeType("audio/ogg")
            .setMediaMetadata(meta)
            .build()

        livePlayer?.updateLiveMetadata(meta)
        exo.stop()
        exo.clearMediaItems()
        exo.setMediaItem(item)
        exo.prepare()
        exo.playWhenReady = autoPlay
        refreshMediaNotification()
    }

    private fun postLiveMetadataUpdateOnMain() {
        mainHandler.post {
            if (!wantListening) return@post
            val meta = buildMediaMetadata()
            // Update MediaSession / notification / lock screen metadata WITHOUT touching ExoPlayer's stream!
            livePlayer?.updateLiveMetadata(meta)
            refreshMediaNotification()
        }
    }

    private fun refreshMediaNotification() {
        val session = mediaSession ?: return
        if (!wantListening) return
        try {
            onUpdateNotification(session, true)
        } catch (_: Exception) {
        }
    }

    private fun scheduleReconnect(reason: String) {
        mainHandler.removeCallbacks(reconnectRunnable)
        reconnectAttempt = (reconnectAttempt + 1).coerceAtMost(5)
        val delayMs = when (reconnectAttempt) {
            1 -> 900L
            2 -> 1_800L
            3 -> 3_000L
            else -> 5_000L
        }
        _audioState.value = _audioState.value.copy(
            status = PhoneAudioStatus.RECONNECTING,
            errorMessage = reason
        )
        mainHandler.postDelayed(reconnectRunnable, delayMs)
    }

    private fun stopListeningInternal() {
        wantListening = false
        reconnectAttempt = 0
        mainHandler.removeCallbacks(reconnectRunnable)
        player?.let {
            it.playWhenReady = false
            it.stop()
            it.clearMediaItems()
        }
        _audioState.value = PhoneAudioState(status = PhoneAudioStatus.STOPPED)
        try {
            ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
        } catch (_: Exception) {
        }
        stopSelf()
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        if (!wantListening) {
            stopSelf()
        }
    }

    override fun onDestroy() {
        if (activeInstance === this) {
            activeInstance = null
        }
        mainHandler.removeCallbacks(reconnectRunnable)
        mediaSession?.let { s ->
            try {
                removeSession(s)
            } catch (_: Exception) {
            }
            s.release()
        }
        mediaSession = null
        livePlayer = null
        player?.release()
        player = null
        _audioState.value = PhoneAudioState(status = PhoneAudioStatus.STOPPED)
        super.onDestroy()
    }

    companion object {
        private const val CHANNEL_ID = "xcmusic_live_radio"
        private const val NOTIFICATION_ID = 1001

        private val streamSeq = AtomicLong(0L)
        private val sessionSeq = AtomicLong(0L)
        private val _audioState = MutableStateFlow(PhoneAudioState())
        val audioState: StateFlow<PhoneAudioState> = _audioState.asStateFlow()

        @Volatile
        private var activeInstance: RadioPlaybackService? = null

        @Volatile
        private var pendingTitle: String = "xcMusic Live Radio"

        @Volatile
        private var pendingArtist: String = ""

        @Volatile
        private var pendingAlbum: String = ""

        @Volatile
        private var pendingStation: String = "xcMusic Radio"

        @Volatile
        private var pendingArtBytes: ByteArray? = null

        private const val ACTION_START_LISTEN = "com.xcmusic.companion.START_LISTEN"
        private const val ACTION_STOP_LISTEN = "com.xcmusic.companion.STOP_LISTEN"

        private const val EXTRA_PROFILE_ID = "profile_id"
        private const val EXTRA_BASE_URL = "base_url"
        private const val EXTRA_TOKEN = "token"
        private const val EXTRA_CERT_FP = "cert_fp"

        fun startListening(
            context: Context,
            profileId: String,
            baseUrl: String,
            token: String,
            certFingerprint: String,
            title: String,
            artist: String,
            album: String,
            stationName: String = "xcMusic Radio",
            artBytes: ByteArray?
        ) {
            pendingTitle = title.ifBlank { stationName.ifBlank { "xcMusic Live Radio" } }
            pendingArtist = artist
            pendingAlbum = album
            pendingStation = stationName.ifBlank { "xcMusic Radio" }
            pendingArtBytes = artBytes

            val intent = Intent(context, RadioPlaybackService::class.java).apply {
                action = ACTION_START_LISTEN
                putExtra(EXTRA_PROFILE_ID, profileId)
                putExtra(EXTRA_BASE_URL, baseUrl)
                putExtra(EXTRA_TOKEN, token)
                putExtra(EXTRA_CERT_FP, certFingerprint)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }

        fun stopListening(context: Context) {
            val inst = activeInstance
            if (inst != null) {
                inst.mainHandler.post { inst.stopListeningInternal() }
                return
            }
            val intent = Intent(context, RadioPlaybackService::class.java).apply {
                action = ACTION_STOP_LISTEN
            }
            try {
                context.startService(intent)
            } catch (_: Exception) {
            }
        }

        /**
         * In-process live metadata push: NEVER calls `startService()` (eliminating Android 12–16
         * BackgroundServiceStartNotAllowedException & Binder TransactionTooLargeException on track changes).
         */
        fun updateNowPlayingMetadata(
            title: String,
            artist: String,
            album: String,
            stationName: String = "xcMusic Radio",
            artBytes: ByteArray?
        ) {
            pendingTitle = title.ifBlank { stationName.ifBlank { "xcMusic Live Radio" } }
            pendingArtist = artist
            pendingAlbum = album
            pendingStation = stationName.ifBlank { "xcMusic Radio" }
            pendingArtBytes = artBytes

            if (_audioState.value.status == PhoneAudioStatus.STOPPED) return
            activeInstance?.postLiveMetadataUpdateOnMain()
        }
    }
}
