package com.xcmusic.companion.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.automirrored.filled.PlaylistPlay
import androidx.compose.material.icons.filled.Checklist
import androidx.compose.material.icons.filled.Clear
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.QueuePlayNext
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.SelectAll
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.ListItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Tab
import androidx.compose.material3.TabRow
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.xcmusic.companion.data.LibraryTracksPage
import com.xcmusic.companion.data.RadioAlbumSummary
import com.xcmusic.companion.data.RadioArtistSummary
import com.xcmusic.companion.data.RadioJsonParsers
import com.xcmusic.companion.data.RadioPlaylistSummary
import com.xcmusic.companion.data.RadioTrack
import com.xcmusic.companion.data.ServerProfile
import com.xcmusic.companion.ui.LibrarySubTab
import java.util.Locale

@OptIn(ExperimentalMaterial3Api::class, ExperimentalFoundationApi::class)
@Composable
fun LibraryScreen(
    profile: ServerProfile?,
    activeTab: LibrarySubTab,
    searchDraft: String,
    searchCommitted: String,
    artistFilter: String,
    albumFilter: String,
    tracksPage: LibraryTracksPage,
    artists: List<RadioArtistSummary>,
    albums: List<RadioAlbumSummary>,
    playlists: List<RadioPlaylistSummary>,
    selectedPlaylistId: Long?,
    selectedPlaylistName: String,
    selectedPlaylistTracks: List<RadioTrack>,
    loading: Boolean,
    onSelectTab: (LibrarySubTab) -> Unit,
    onSearchDraftChange: (String) -> Unit,
    onCommitSearch: () -> Unit,
    onClearFilters: () -> Unit,
    onLoadMoreTracks: () -> Unit,
    onDrillDownArtist: (String) -> Unit,
    onDrillDownAlbum: (String, String) -> Unit,
    onOpenPlaylist: (RadioPlaylistSummary) -> Unit,
    onClosePlaylist: () -> Unit,
    onPlayTrack: (RadioTrack) -> Unit,
    onPlayTracks: (List<RadioTrack>) -> Unit,
    onPlayNextTrack: (RadioTrack) -> Unit,
    onEnqueueTrack: (RadioTrack) -> Unit,
    onEnqueueTracks: (List<RadioTrack>, Boolean) -> Unit,
    onPlayPlaylist: (RadioPlaylistSummary) -> Unit,
    onDownloadTrack: (RadioTrack) -> Unit,
    onDownloadTracks: (List<RadioTrack>) -> Unit,
    modifier: Modifier = Modifier
) {
    val authed = profile?.isAuthenticated == true
    val canControl = profile?.canControl == true
    val canDownloadUser = profile?.canDownload == true
    val haptic = LocalHapticFeedback.current
    var actionTrack by remember { mutableStateOf<RadioTrack?>(null) }

    // Ordered multi-selection preserving user pick order for fast bulk enqueueing
    var selectionMode by remember { mutableStateOf(false) }
    var selectedTrackMap by remember { mutableStateOf<LinkedHashMap<String, RadioTrack>>(LinkedHashMap()) }

    fun toggleTrackSelection(trk: RadioTrack) {
        val next = LinkedHashMap(selectedTrackMap)
        if (next.containsKey(trk.trackId)) {
            next.remove(trk.trackId)
        } else {
            next[trk.trackId] = trk
        }
        selectedTrackMap = next
        if (next.isNotEmpty()) selectionMode = true
    }

    fun exitSelection() {
        selectionMode = false
        selectedTrackMap = LinkedHashMap()
    }

    if (!authed) {
        Box(
            modifier = modifier
                .fillMaxSize()
                .padding(24.dp),
            contentAlignment = Alignment.Center
        ) {
            Text(
                text = "Pair a user account to browse the host's read-only federated library, structured '?' search, and playlists.",
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }
        return
    }

    actionTrack?.let { trk ->
        ModalBottomSheet(onDismissRequest = { actionTrack = null }) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(bottom = 24.dp)
            ) {
                Column(modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp)) {
                    Text(
                        text = trk.displayTitle,
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.Bold,
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis
                    )
                    Text(
                        text = "${trk.displayArtist} • ${trk.album.ifBlank { "Single" }} • ${trk.source}",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
                if (canControl) {
                    ListItem(
                        headlineContent = { Text("Play Now on Host") },
                        leadingContent = { Icon(Icons.Filled.PlayArrow, contentDescription = null) },
                        modifier = Modifier.clickable {
                            actionTrack = null
                            onPlayTrack(trk)
                        }
                    )
                    ListItem(
                        headlineContent = { Text("Play Next in Host Queue") },
                        leadingContent = { Icon(Icons.Filled.QueuePlayNext, contentDescription = null) },
                        modifier = Modifier.clickable {
                            actionTrack = null
                            onPlayNextTrack(trk)
                        }
                    )
                    ListItem(
                        headlineContent = { Text("Add to Host Queue") },
                        leadingContent = { Icon(Icons.AutoMirrored.Filled.PlaylistAdd, contentDescription = null) },
                        modifier = Modifier.clickable {
                            actionTrack = null
                            onEnqueueTrack(trk)
                        }
                    )
                }
                if (canDownloadUser && trk.canDownload) {
                    ListItem(
                        headlineContent = { Text("Download to Music/xcMusic/") },
                        supportingContent = { Text("Offline file for local Android music players") },
                        leadingContent = {
                            Icon(
                                Icons.Filled.Download,
                                contentDescription = null,
                                tint = MaterialTheme.colorScheme.primary
                            )
                        },
                        modifier = Modifier.clickable {
                            actionTrack = null
                            onDownloadTrack(trk)
                        }
                    )
                }
            }
        }
    }

    Column(modifier = modifier.fillMaxSize()) {
        // Structured '?' Search Input Bar
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            OutlinedTextField(
                value = searchDraft,
                onValueChange = onSearchDraftChange,
                placeholder = {
                    Text(
                        "Search or ?bpm>=120 ?key=8A",
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                },
                singleLine = true,
                leadingIcon = { Icon(Icons.Filled.Search, contentDescription = null) },
                trailingIcon = {
                    if (searchDraft.isNotEmpty() || searchCommitted.isNotEmpty() ||
                        artistFilter.isNotEmpty() || albumFilter.isNotEmpty()
                    ) {
                        IconButton(onClick = onClearFilters) {
                            Icon(Icons.Filled.Clear, contentDescription = "Clear search")
                        }
                    }
                },
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                keyboardActions = KeyboardActions(onSearch = { onCommitSearch() }),
                modifier = Modifier.weight(1f)
            )
            Spacer(Modifier.width(6.dp))
            OutlinedButton(onClick = onCommitSearch) {
                Text("Go")
            }
        }

        // Active Artist/Album Filter Chip
        if (artistFilter.isNotBlank() || albumFilter.isNotBlank()) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 12.dp, vertical = 2.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                if (artistFilter.isNotBlank()) {
                    AssistChip(onClick = onClearFilters, label = { Text("Artist: $artistFilter ✕") })
                }
                if (albumFilter.isNotBlank()) {
                    AssistChip(onClick = onClearFilters, label = { Text("Album: $albumFilter ✕") })
                }
            }
        }

        // Sub-Tabs: Tracks / Artists / Albums / Playlists
        TabRow(selectedTabIndex = activeTab.ordinal) {
            LibrarySubTab.entries.forEach { tab ->
                val title = when (tab) {
                    LibrarySubTab.TRACKS -> "Tracks"
                    LibrarySubTab.ARTISTS -> "Artists"
                    LibrarySubTab.ALBUMS -> "Albums"
                    LibrarySubTab.PLAYLISTS -> "Playlists"
                }
                Tab(
                    selected = activeTab == tab,
                    onClick = { onSelectTab(tab) },
                    text = { Text(title, maxLines = 1) }
                )
            }
        }

        // Bulk Multi-Selection Bar (active whenever user long-presses or toggles multi-select)
        if (selectionMode && (canControl || canDownloadUser)) {
            val selectedList = selectedTrackMap.values.toList()
            val visibleCandidates = when {
                activeTab == LibrarySubTab.TRACKS -> tracksPage.tracks
                activeTab == LibrarySubTab.PLAYLISTS && selectedPlaylistId != null -> selectedPlaylistTracks
                else -> emptyList()
            }
            Surface(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 10.dp, vertical = 6.dp),
                shape = RoundedCornerShape(12.dp),
                color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.55f),
                border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.6f))
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 8.dp, vertical = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        IconButton(onClick = { exitSelection() }, modifier = Modifier.size(34.dp)) {
                            Icon(Icons.Filled.Close, contentDescription = "Close multi-select")
                        }
                        Text(
                            text = "${selectedList.size} selected",
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.Bold,
                            modifier = Modifier.weight(1f)
                        )
                        if (visibleCandidates.isNotEmpty()) {
                            IconButton(
                                onClick = {
                                    val allSelected = visibleCandidates.all { selectedTrackMap.containsKey(it.trackId) }
                                    val next = LinkedHashMap(selectedTrackMap)
                                    if (allSelected) {
                                        visibleCandidates.forEach { next.remove(it.trackId) }
                                    } else {
                                        visibleCandidates.forEach { next[it.trackId] = it }
                                    }
                                    selectedTrackMap = next
                                },
                                modifier = Modifier.size(34.dp)
                            ) {
                                Icon(Icons.Filled.SelectAll, contentDescription = "Select all shown", modifier = Modifier.size(20.dp))
                            }
                        }
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        val compactPadding = PaddingValues(horizontal = 10.dp, vertical = 6.dp)
                        if (canControl) {
                            FilledTonalButton(
                                onClick = {
                                    onEnqueueTracks(selectedList, false)
                                    exitSelection()
                                },
                                enabled = selectedList.isNotEmpty(),
                                contentPadding = compactPadding,
                                modifier = Modifier.weight(1.25f)
                            ) {
                                Icon(Icons.AutoMirrored.Filled.PlaylistAdd, contentDescription = null, modifier = Modifier.size(16.dp))
                                Spacer(Modifier.width(4.dp))
                                Text("Enqueue", maxLines = 1, softWrap = false)
                            }
                            FilledTonalButton(
                                onClick = {
                                    onEnqueueTracks(selectedList, true)
                                    exitSelection()
                                },
                                enabled = selectedList.isNotEmpty(),
                                contentPadding = compactPadding,
                                modifier = Modifier.weight(1f)
                            ) {
                                Icon(Icons.Filled.QueuePlayNext, contentDescription = null, modifier = Modifier.size(16.dp))
                                Spacer(Modifier.width(4.dp))
                                Text("Next", maxLines = 1, softWrap = false)
                            }
                            OutlinedButton(
                                onClick = {
                                    onPlayTracks(selectedList)
                                    exitSelection()
                                },
                                enabled = selectedList.isNotEmpty(),
                                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp)
                            ) {
                                Icon(Icons.Filled.PlayArrow, contentDescription = "Play selected now", modifier = Modifier.size(18.dp))
                            }
                        }
                        if (canDownloadUser && selectedList.any { it.canDownload }) {
                            OutlinedButton(
                                onClick = {
                                    onDownloadTracks(selectedList)
                                    exitSelection()
                                },
                                enabled = selectedList.isNotEmpty(),
                                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp)
                            ) {
                                Icon(Icons.Filled.Download, contentDescription = "Download selected", modifier = Modifier.size(18.dp))
                            }
                        }
                    }
                }
            }
        }

        if (loading && tracksPage.tracks.isEmpty() && artists.isEmpty() && albums.isEmpty() && playlists.isEmpty()) {
            Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                CircularProgressIndicator()
            }
            return
        }

        when (activeTab) {
            LibrarySubTab.TRACKS -> {
                LazyColumn(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(horizontal = 10.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    item {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(top = 6.dp, start = 4.dp, end = 2.dp),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Text(
                                text = "Showing ${tracksPage.tracks.size} of ${tracksPage.total} read-only tracks",
                                style = MaterialTheme.typography.labelSmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant
                            )
                            if ((canControl || canDownloadUser) && tracksPage.tracks.isNotEmpty() && !selectionMode) {
                                IconButton(
                                    onClick = { selectionMode = true },
                                    modifier = Modifier.size(30.dp)
                                ) {
                                    Icon(
                                        Icons.Filled.Checklist,
                                        contentDescription = "Multi-select tracks",
                                        modifier = Modifier.size(18.dp)
                                    )
                                }
                            }
                        }
                    }
                    items(tracksPage.tracks, key = { it.trackId }) { trk ->
                        val isSelected = selectedTrackMap.containsKey(trk.trackId)
                        TrackRowCard(
                            track = trk,
                            canControl = canControl,
                            selectionMode = selectionMode,
                            selected = isSelected,
                            onTap = {
                                if (selectionMode) {
                                    toggleTrackSelection(trk)
                                } else if (canControl) {
                                    onPlayTrack(trk)
                                } else {
                                    actionTrack = trk
                                }
                            },
                            onLongPress = {
                                if (canControl || canDownloadUser) {
                                    haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                    toggleTrackSelection(trk)
                                }
                            },
                            onMore = { actionTrack = trk }
                        )
                    }
                    if (tracksPage.tracks.size < tracksPage.total) {
                        item {
                            Box(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(vertical = 8.dp),
                                contentAlignment = Alignment.Center
                            ) {
                                OutlinedButton(onClick = onLoadMoreTracks, enabled = !loading) {
                                    Text(if (loading) "Loading..." else "Load More")
                                }
                            }
                        }
                    }
                    item { Spacer(Modifier.height(12.dp)) }
                }
            }

            LibrarySubTab.ARTISTS -> {
                LazyColumn(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(horizontal = 10.dp, vertical = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    items(artists, key = { it.artist }) { art ->
                        Surface(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clickable { onDrillDownArtist(art.artist) },
                            shape = RoundedCornerShape(10.dp),
                            color = MaterialTheme.colorScheme.surface
                        ) {
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(12.dp),
                                horizontalArrangement = Arrangement.SpaceBetween,
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                Text(
                                    text = art.artist,
                                    style = MaterialTheme.typography.bodyLarge,
                                    fontWeight = FontWeight.Medium,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                    modifier = Modifier.weight(1f)
                                )
                                Text(
                                    text = "${art.tracks} tracks",
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant
                                )
                            }
                        }
                    }
                }
            }

            LibrarySubTab.ALBUMS -> {
                LazyColumn(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(horizontal = 10.dp, vertical = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    items(albums, key = { "${it.album}_${it.year}_${it.artist}" }) { alb ->
                        Surface(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clickable { onDrillDownAlbum(alb.album, alb.artist) },
                            shape = RoundedCornerShape(10.dp),
                            color = MaterialTheme.colorScheme.surface
                        ) {
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(12.dp),
                                horizontalArrangement = Arrangement.SpaceBetween,
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                Column(modifier = Modifier.weight(1f)) {
                                    Text(
                                        text = alb.album,
                                        style = MaterialTheme.typography.bodyLarge,
                                        fontWeight = FontWeight.Medium,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis
                                    )
                                    Text(
                                        text = buildString {
                                            append(alb.artist.ifBlank { "Various Artists" })
                                            if (alb.year > 0) append(" • ${alb.year}")
                                        },
                                        style = MaterialTheme.typography.bodySmall,
                                        color = MaterialTheme.colorScheme.onSurfaceVariant
                                    )
                                }
                                Text(
                                    text = "${alb.tracks} tracks",
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant
                                )
                            }
                        }
                    }
                }
            }

            LibrarySubTab.PLAYLISTS -> {
                if (selectedPlaylistId != null) {
                    Column(modifier = Modifier.fillMaxSize()) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(horizontal = 8.dp, vertical = 4.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            IconButton(onClick = onClosePlaylist) {
                                Icon(Icons.AutoMirrored.Filled.ArrowBack, contentDescription = "Back")
                            }
                            Text(
                                text = selectedPlaylistName,
                                style = MaterialTheme.typography.titleMedium,
                                fontWeight = FontWeight.Bold,
                                modifier = Modifier.weight(1f),
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                            if ((canControl || canDownloadUser) && selectedPlaylistTracks.isNotEmpty() && !selectionMode) {
                                IconButton(onClick = { selectionMode = true }) {
                                    Icon(Icons.Filled.Checklist, contentDescription = "Multi-select playlist tracks")
                                }
                            }
                        }
                        LazyColumn(
                            modifier = Modifier
                                .fillMaxSize()
                                .padding(horizontal = 10.dp),
                            verticalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            items(selectedPlaylistTracks, key = { it.trackId }) { trk ->
                                val isSelected = selectedTrackMap.containsKey(trk.trackId)
                                TrackRowCard(
                                    track = trk,
                                    canControl = canControl,
                                    selectionMode = selectionMode,
                                    selected = isSelected,
                                    onTap = {
                                        if (selectionMode) {
                                            toggleTrackSelection(trk)
                                        } else if (canControl) {
                                            onPlayTrack(trk)
                                        } else {
                                            actionTrack = trk
                                        }
                                    },
                                    onLongPress = {
                                        if (canControl || canDownloadUser) {
                                            haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                            toggleTrackSelection(trk)
                                        }
                                    },
                                    onMore = { actionTrack = trk }
                                )
                            }
                        }
                    }
                } else {
                    LazyColumn(
                        modifier = Modifier
                            .fillMaxSize()
                            .padding(horizontal = 10.dp, vertical = 6.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        items(playlists, key = { it.playlistId }) { pl ->
                            Surface(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clickable { onOpenPlaylist(pl) },
                                shape = RoundedCornerShape(10.dp),
                                color = MaterialTheme.colorScheme.surface
                            ) {
                                Row(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .padding(12.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Column(modifier = Modifier.weight(1f)) {
                                        Text(
                                            text = pl.name,
                                            style = MaterialTheme.typography.bodyLarge,
                                            fontWeight = FontWeight.Medium
                                        )
                                        Text(
                                            text = "${pl.trackCount} tracks",
                                            style = MaterialTheme.typography.bodySmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant
                                        )
                                    }
                                    if (canControl) {
                                        IconButton(onClick = { onPlayPlaylist(pl) }) {
                                            Icon(
                                                Icons.AutoMirrored.Filled.PlaylistPlay,
                                                contentDescription = "Play playlist on host",
                                                tint = MaterialTheme.colorScheme.primary
                                            )
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun TrackRowCard(
    track: RadioTrack,
    canControl: Boolean,
    selectionMode: Boolean,
    selected: Boolean,
    onTap: () -> Unit,
    onLongPress: () -> Unit,
    onMore: () -> Unit
) {
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .combinedClickable(onClick = onTap, onLongClick = onLongPress),
        shape = RoundedCornerShape(10.dp),
        color = if (selected) {
            MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.50f)
        } else {
            MaterialTheme.colorScheme.surface
        },
        border = if (selected) {
            BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.7f))
        } else {
            null
        }
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 9.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            if (selectionMode) {
                Checkbox(
                    checked = selected,
                    onCheckedChange = { onTap() },
                    modifier = Modifier.size(28.dp)
                )
                Spacer(Modifier.width(8.dp))
            }
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = track.displayTitle,
                    style = MaterialTheme.typography.bodyMedium,
                    fontWeight = FontWeight.SemiBold,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
                val meta = buildString {
                    append(track.displayArtist)
                    if (track.album.isNotBlank()) append(" • ${track.album}")
                }
                Text(
                    text = meta,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
                val badges = buildString {
                    append(RadioJsonParsers.formatDuration(track.durationSec))
                    if (track.codec.isNotBlank()) append(" • ${track.codec}")
                    if (track.bpm > 1.0) {
                        append(String.format(Locale.US, " • %.0f BPM %s", track.bpm, track.keyLabel))
                    }
                    if (track.source != "Local") append(" • ${track.source}")
                }
                Text(
                    text = badges,
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.85f),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
            if (canControl || track.canDownload) {
                IconButton(onClick = onMore, modifier = Modifier.size(34.dp)) {
                    Icon(Icons.Filled.MoreVert, contentDescription = "Track actions", modifier = Modifier.size(20.dp))
                }
            }
        }
    }
}
