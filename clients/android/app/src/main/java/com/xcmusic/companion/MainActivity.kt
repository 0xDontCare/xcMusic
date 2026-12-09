package com.xcmusic.companion

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.QueueMusic
import androidx.compose.material.icons.filled.Album
import androidx.compose.material.icons.filled.AutoAwesome
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.LibraryMusic
import androidx.compose.material.icons.filled.QrCodeScanner
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.Badge
import androidx.compose.material3.BadgedBox
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat
import com.xcmusic.companion.data.DownloadStatus
import com.xcmusic.companion.ui.ConnectionStatus
import com.xcmusic.companion.ui.RadioViewModel
import com.xcmusic.companion.ui.components.DownloadsSheet
import com.xcmusic.companion.ui.components.ListenStrip
import com.xcmusic.companion.ui.components.PairingDialog
import com.xcmusic.companion.ui.components.ServerSwitcherSheet
import com.xcmusic.companion.ui.screens.AutoDjScreen
import com.xcmusic.companion.ui.screens.LibraryScreen
import com.xcmusic.companion.ui.screens.NowPlayingScreen
import com.xcmusic.companion.ui.screens.QueueScreen
import com.xcmusic.companion.ui.theme.XcColors
import com.xcmusic.companion.ui.theme.XcMusicTheme

class MainActivity : ComponentActivity() {

    private val vm: RadioViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        handleIntent(intent)
        setContent {
            XcMusicCompanionApp(vm = vm)
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleIntent(intent)
    }

    private fun handleIntent(intent: Intent?) {
        val data = intent?.dataString ?: return
        if (data.startsWith("xcmusic-radio://", ignoreCase = true)) {
            vm.handleIncomingPairingUri(data)
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun XcMusicCompanionApp(vm: RadioViewModel) {
    val state by vm.uiState.collectAsState()
    val phoneAudio by vm.phoneAudioState.collectAsState()
    val downloads by vm.downloads.collectAsState()
    val context = LocalContext.current

    var selectedTab by remember { mutableIntStateOf(0) } // 0=NowPlaying, 1=Queue, 2=Library, 3=AutoDJ
    var showPairingDialog by remember { mutableStateOf(false) }
    var showServerSheet by remember { mutableStateOf(false) }
    var showDownloadsSheet by remember { mutableStateOf(false) }
    val snackbarHostState = remember { SnackbarHostState() }

    val notifPermLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { _ ->
        vm.togglePhoneListening()
    }

    val onRequestToggleListen: () -> Unit = {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            ContextCompat.checkSelfPermission(context, Manifest.permission.POST_NOTIFICATIONS) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            notifPermLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            vm.togglePhoneListening()
        }
    }

    LaunchedEffect(state.pendingDeepLinkPair) {
        if (state.pendingDeepLinkPair != null) {
            showPairingDialog = true
        }
    }

    LaunchedEffect(state.snackbarMessage) {
        if (state.snackbarMessage.isNotBlank()) {
            snackbarHostState.showSnackbar(state.snackbarMessage)
            vm.clearSnackbar()
        }
    }

    XcMusicTheme(themeMode = state.themeMode) {
        if (showPairingDialog) {
            PairingDialog(
                initialPrefill = state.pendingDeepLinkPair,
                busy = state.pairingBusy,
                errorMsg = state.pairingError,
                onPairUser = { url, code, fp, devName ->
                    vm.pairWithServer(url, code, fp, devName) {
                        showPairingDialog = false
                        vm.consumePendingDeepLinkPair()
                    }
                },
                onConnectGuest = { url, fp ->
                    vm.connectGuestListenOnly(url, fp) {
                        showPairingDialog = false
                        vm.consumePendingDeepLinkPair()
                    }
                },
                onDismiss = {
                    showPairingDialog = false
                    vm.clearPairingError()
                    vm.consumePendingDeepLinkPair()
                }
            )
        }

        if (showServerSheet) {
            ServerSwitcherSheet(
                profiles = state.profiles,
                activeProfileId = state.activeProfile?.id,
                themeMode = state.themeMode,
                hostAppVersion = state.hostAppVersion,
                hostApiVersion = state.hostApiVersion,
                apiCompatible = state.apiCompatible,
                onSelectProfile = vm::selectProfile,
                onRemoveProfile = { vm.removeProfile(it, revokeOnHost = true) },
                onAddNewServer = { showPairingDialog = true },
                onSelectTheme = vm::setThemeMode,
                onDismiss = { showServerSheet = false }
            )
        }

        if (showDownloadsSheet) {
            DownloadsSheet(
                downloads = downloads,
                onCancelDownload = vm::cancelDownload,
                onClearFinished = vm::clearFinishedDownloads,
                onDismiss = { showDownloadsSheet = false }
            )
        }

        val activeDownloadsCount = downloads.count {
            it.status == DownloadStatus.QUEUED || it.status == DownloadStatus.DOWNLOADING
        }

        Scaffold(
            snackbarHost = { SnackbarHost(snackbarHostState) },
            topBar = {
                TopAppBar(
                    colors = TopAppBarDefaults.topAppBarColors(
                        containerColor = MaterialTheme.colorScheme.surface
                    ),
                    title = {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            modifier = Modifier.clickable { showServerSheet = true }
                        ) {
                            Column {
                                Row(verticalAlignment = Alignment.CenterVertically) {
                                    Text(
                                        text = state.activeProfile?.stationName ?: "xcMusic Radio",
                                        style = MaterialTheme.typography.titleMedium,
                                        fontWeight = FontWeight.Bold,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis
                                    )
                                    Icon(
                                        Icons.Filled.KeyboardArrowDown,
                                        contentDescription = "Switch server",
                                        modifier = Modifier.size(18.dp)
                                    )
                                }
                                if (state.activeProfile != null) {
                                    val sub = when (state.connectionStatus) {
                                        ConnectionStatus.CONNECTED ->
                                            if (state.nowPlaying.broadcasting) {
                                                val lc = state.nowPlaying.listeners
                                                val lLabel = if (lc == 1) "listener" else "listeners"
                                                "ON AIR • $lc $lLabel"
                                            } else {
                                                "Connected • Broadcast Offline"
                                            }
                                        ConnectionStatus.CONNECTING -> "Connecting..."
                                        ConnectionStatus.RECONNECTING -> "Reconnecting..."
                                        ConnectionStatus.UNAUTHORIZED -> "Session expired — Re-pair"
                                        ConnectionStatus.ERROR -> state.connectionMessage.ifBlank { "Error" }
                                        ConnectionStatus.DISCONNECTED -> "Disconnected"
                                    }
                                    Text(
                                        text = sub,
                                        style = MaterialTheme.typography.labelSmall,
                                        color = if (state.connectionStatus == ConnectionStatus.CONNECTED && state.nowPlaying.broadcasting) {
                                            XcColors.EmeraldOk
                                        } else {
                                            MaterialTheme.colorScheme.onSurfaceVariant
                                        },
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis
                                    )
                                }
                            }
                        }
                    },
                    actions = {
                        if (state.activeProfile != null && state.nowPlaying.broadcasting) {
                            Surface(
                                shape = RoundedCornerShape(999.dp),
                                color = XcColors.LiveRed.copy(alpha = 0.2f),
                                modifier = Modifier.padding(end = 4.dp)
                            ) {
                                Row(
                                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 3.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Box(
                                        modifier = Modifier
                                            .size(7.dp)
                                            .clip(CircleShape)
                                            .background(XcColors.LiveRed)
                                    )
                                    Spacer(Modifier.width(5.dp))
                                    Text(
                                        text = "LIVE",
                                        style = MaterialTheme.typography.labelSmall,
                                        fontWeight = FontWeight.Bold,
                                        color = XcColors.LiveRed
                                    )
                                }
                            }
                        }
                        IconButton(onClick = { showDownloadsSheet = true }) {
                            BadgedBox(
                                badge = {
                                    if (activeDownloadsCount > 0) {
                                        Badge { Text("$activeDownloadsCount") }
                                    }
                                }
                            ) {
                                Icon(Icons.Filled.Download, contentDescription = "Downloads")
                            }
                        }
                        IconButton(onClick = { showServerSheet = true }) {
                            Icon(Icons.Filled.Settings, contentDescription = "Servers & Settings")
                        }
                    }
                )
            },
            bottomBar = {
                Column {
                    if (state.activeProfile != null) {
                        ListenStrip(
                            phoneAudio = phoneAudio,
                            stationName = state.nowPlaying.stationName,
                            bitrateKbps = state.nowPlaying.bitrateKbps,
                            broadcasting = state.nowPlaying.broadcasting,
                            onToggleListen = onRequestToggleListen,
                            onRejoinLive = vm::rejoinPhoneLiveEdge
                        )
                    }
                    NavigationBar {
                        NavigationBarItem(
                            selected = selectedTab == 0,
                            onClick = { selectedTab = 0 },
                            icon = { Icon(Icons.Filled.Album, contentDescription = null) },
                            label = { Text("Playing") }
                        )
                        NavigationBarItem(
                            selected = selectedTab == 1,
                            onClick = {
                                selectedTab = 1
                                vm.refreshQueue()
                            },
                            icon = { Icon(Icons.AutoMirrored.Filled.QueueMusic, contentDescription = null) },
                            label = { Text("Queue") }
                        )
                        NavigationBarItem(
                            selected = selectedTab == 2,
                            onClick = {
                                selectedTab = 2
                                vm.refreshLibraryCurrentTab()
                            },
                            icon = { Icon(Icons.Filled.LibraryMusic, contentDescription = null) },
                            label = { Text("Library") }
                        )
                        NavigationBarItem(
                            selected = selectedTab == 3,
                            onClick = { selectedTab = 3 },
                            icon = { Icon(Icons.Filled.AutoAwesome, contentDescription = null) },
                            label = { Text("AutoDJ") }
                        )
                    }
                }
            }
        ) { innerPadding ->
            val contentMod = Modifier
                .fillMaxSize()
                .padding(innerPadding)

            if (state.activeProfile == null) {
                EmptyWelcomeScreen(
                    onOpenPairing = { showPairingDialog = true },
                    modifier = contentMod
                )
            } else {
                Column(modifier = contentMod) {
                    if (state.connectionStatus == ConnectionStatus.RECONNECTING ||
                        state.connectionStatus == ConnectionStatus.ERROR ||
                        state.connectionStatus == ConnectionStatus.UNAUTHORIZED
                    ) {
                        Surface(
                            color = MaterialTheme.colorScheme.error.copy(alpha = 0.16f),
                            modifier = Modifier.fillMaxWidth()
                        ) {
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(horizontal = 12.dp, vertical = 6.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.SpaceBetween
                            ) {
                                Text(
                                    text = state.connectionMessage.ifBlank { "Host connection interrupted" },
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.error,
                                    modifier = Modifier.weight(1f),
                                    maxLines = 2
                                )
                                IconButton(
                                    onClick = {
                                        if (state.connectionStatus == ConnectionStatus.UNAUTHORIZED) {
                                            showPairingDialog = true
                                        } else {
                                            vm.reconnectActiveProfile()
                                        }
                                    },
                                    modifier = Modifier.size(32.dp)
                                ) {
                                    Icon(
                                        Icons.Filled.Refresh,
                                        contentDescription = "Retry",
                                        tint = MaterialTheme.colorScheme.error
                                    )
                                }
                            }
                        }
                    }

                    when (selectedTab) {
                        0 -> NowPlayingScreen(
                            profile = state.activeProfile,
                            nowPlaying = state.nowPlaying,
                            elapsedSec = state.displayElapsedSec,
                            artwork = state.currentArtwork,
                            onHostAction = vm::hostPlaybackAction,
                            onHostSeek = vm::hostSeek,
                            onToggleShuffle = vm::hostToggleShuffle,
                            onCycleRepeat = vm::hostCycleRepeat,
                            onDownloadCurrent = vm::downloadTrack
                        )
                        1 -> QueueScreen(
                            profile = state.activeProfile,
                            queue = state.queue,
                            loading = state.queueLoading,
                            onRefresh = vm::refreshQueue,
                            onJumpToIndex = vm::hostQueueJump,
                            onMoveItem = vm::hostQueueMove,
                            onMoveIndices = vm::hostQueueMoveIndices,
                            onRemoveIndex = vm::hostQueueRemove,
                            onRemoveIndices = vm::hostQueueRemoveIndices,
                            onClearQueue = vm::hostQueueClear
                        )
                        2 -> LibraryScreen(
                            profile = state.activeProfile,
                            activeTab = state.libraryTab,
                            searchDraft = state.librarySearchDraft,
                            searchCommitted = state.librarySearchCommitted,
                            artistFilter = state.libraryArtistFilter,
                            albumFilter = state.libraryAlbumFilter,
                            tracksPage = state.libraryTracks,
                            artists = state.libraryArtists,
                            albums = state.libraryAlbums,
                            playlists = state.playlists,
                            selectedPlaylistId = state.selectedPlaylistId,
                            selectedPlaylistName = state.selectedPlaylistName,
                            selectedPlaylistTracks = state.selectedPlaylistTracks,
                            loading = state.libraryLoading,
                            onSelectTab = vm::setLibraryTab,
                            onSearchDraftChange = vm::updateLibrarySearchDraft,
                            onCommitSearch = vm::commitLibrarySearch,
                            onClearFilters = vm::clearLibraryFilters,
                            onLoadMoreTracks = {
                                vm.loadLibraryTracks(
                                    offset = state.libraryTracks.tracks.size,
                                    append = true
                                )
                            },
                            onDrillDownArtist = vm::drillDownArtist,
                            onDrillDownAlbum = vm::drillDownAlbum,
                            onOpenPlaylist = vm::openPlaylist,
                            onClosePlaylist = vm::closePlaylistDetail,
                            onPlayTrack = vm::hostPlayTrack,
                            onPlayTracks = vm::hostPlayTracks,
                            onPlayNextTrack = { vm.hostEnqueueTrack(it, playNext = true) },
                            onEnqueueTrack = { vm.hostEnqueueTrack(it, playNext = false) },
                            onEnqueueTracks = { trks, next -> vm.hostEnqueueTracks(trks, playNext = next) },
                            onPlayPlaylist = vm::hostPlayPlaylist,
                            onDownloadTrack = vm::downloadTrack,
                            onDownloadTracks = vm::downloadTracks
                        )
                        3 -> AutoDjScreen(
                            profile = state.activeProfile,
                            nowPlaying = state.nowPlaying,
                            onSetAutoDjEnabled = vm::hostSetAutoDjEnabled,
                            onSetAutoDjSource = vm::hostSetAutoDjSource,
                            onSetAutoDjAllowFx = vm::hostSetAutoDjAllowFx,
                            onSetMusicSquareEnabled = vm::hostSetMusicSquareEnabled,
                            onUpdateMusicSquare = vm::hostUpdateMusicSquare
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun EmptyWelcomeScreen(
    onOpenPairing: () -> Unit,
    modifier: Modifier = Modifier
) {
    Column(
        modifier = modifier.padding(32.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center
    ) {
        Surface(
            modifier = Modifier.size(84.dp),
            shape = CircleShape,
            color = MaterialTheme.colorScheme.primaryContainer
        ) {
            Box(contentAlignment = Alignment.Center) {
                Icon(
                    Icons.Filled.Album,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(48.dp)
                )
            }
        }
        Spacer(Modifier.height(20.dp))
        Text(
            text = "xcMusic Live Radio Companion",
            style = MaterialTheme.typography.headlineSmall,
            fontWeight = FontWeight.Bold,
            textAlign = TextAlign.Center
        )
        Spacer(Modifier.height(8.dp))
        Text(
            text = "Tune into your host's live Ogg/Opus broadcast, browse your federated library read-only, and control Playback, Queue, AutoDJ & Music Squares remotely.",
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            textAlign = TextAlign.Center
        )
        Spacer(Modifier.height(24.dp))
        Button(onClick = onOpenPairing) {
            Icon(Icons.Filled.QrCodeScanner, contentDescription = null)
            Spacer(Modifier.width(8.dp))
            Text("Pair with QR Code or URL")
        }
    }
}
