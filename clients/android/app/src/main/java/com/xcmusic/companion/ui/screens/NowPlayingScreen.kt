package com.xcmusic.companion.ui.screens

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.MusicNote
import androidx.compose.material.icons.filled.Pause
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Repeat
import androidx.compose.material.icons.filled.RepeatOne
import androidx.compose.material.icons.filled.Shuffle
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material.icons.filled.SkipPrevious
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.FilledIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.xcmusic.companion.data.NowPlayingState
import com.xcmusic.companion.data.RadioJsonParsers
import com.xcmusic.companion.data.RadioTrack
import com.xcmusic.companion.data.ServerProfile
import com.xcmusic.companion.ui.theme.XcColors
import java.util.Locale

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun NowPlayingScreen(
    profile: ServerProfile?,
    nowPlaying: NowPlayingState,
    elapsedSec: Double,
    artwork: Bitmap?,
    onHostAction: (String) -> Unit,
    onHostSeek: (Double) -> Unit,
    onToggleShuffle: () -> Unit,
    onCycleRepeat: () -> Unit,
    onDownloadCurrent: (RadioTrack) -> Unit,
    modifier: Modifier = Modifier
) {
    val canControl = profile?.canControl == true
    val track = nowPlaying.track
    val canDownloadTrack = profile?.canDownload == true && track?.canDownload == true

    var draggingSeek by remember { mutableStateOf(false) }
    var dragSeekFrac by remember { mutableFloatStateOf(0f) }

    val duration = nowPlaying.durationSec.coerceAtLeast(0.0)
    val liveFrac = if (duration > 0.01) (elapsedSec / duration).toFloat().coerceIn(0f, 1f) else 0f
    val shownFrac = if (draggingSeek) dragSeekFrac else liveFrac
    val shownElapsed = if (draggingSeek) (dragSeekFrac * duration) else elapsedSec

    Column(
        modifier = modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 18.dp, vertical = 14.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        // Cover Art Box
        Surface(
            modifier = Modifier
                .fillMaxWidth(0.64f)
                .aspectRatio(1f),
            shape = RoundedCornerShape(16.dp),
            color = MaterialTheme.colorScheme.surfaceVariant,
            tonalElevation = 4.dp
        ) {
            if (artwork != null) {
                Image(
                    bitmap = artwork.asImageBitmap(),
                    contentDescription = "Album Cover",
                    contentScale = ContentScale.Crop,
                    modifier = Modifier.fillMaxSize()
                )
            } else {
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .background(MaterialTheme.colorScheme.surfaceVariant),
                    contentAlignment = Alignment.Center
                ) {
                    Icon(
                        imageVector = Icons.Filled.MusicNote,
                        contentDescription = null,
                        tint = MaterialTheme.colorScheme.primary.copy(alpha = 0.55f),
                        modifier = Modifier.size(72.dp)
                    )
                }
            }
        }

        // Track Title / Artist / Album
        Column(
            modifier = Modifier.fillMaxWidth(),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            Text(
                text = track?.displayTitle ?: "Idle — Waiting for Host Playback",
                style = MaterialTheme.typography.titleLarge,
                fontWeight = FontWeight.Bold,
                textAlign = TextAlign.Center,
                maxLines = 2,
                overflow = TextOverflow.Ellipsis
            )
            Spacer(Modifier.height(2.dp))
            Text(
                text = track?.displayArtist ?: nowPlaying.stationName,
                style = MaterialTheme.typography.titleSmall,
                color = MaterialTheme.colorScheme.primary,
                textAlign = TextAlign.Center,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis
            )
            if (!track?.album.isNullOrBlank()) {
                Text(
                    text = buildString {
                        append(track!!.album)
                        if (track.year > 0) append(" (${track.year})")
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    textAlign = TextAlign.Center,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }

        // Audio / MIR / AutoDJ Metadata Chips
        FlowRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.CenterHorizontally),
            verticalArrangement = Arrangement.spacedBy(4.dp)
        ) {
            if (!track?.codec.isNullOrBlank()) {
                AssistChip(
                    onClick = {},
                    label = {
                        Text(
                            if (track!!.bitrateKbps > 0) "${track.codec} ${track.bitrateKbps}k" else track.codec,
                            style = MaterialTheme.typography.labelSmall
                        )
                    }
                )
            }
            if ((track?.bpm ?: 0.0) > 1.0) {
                AssistChip(
                    onClick = {},
                    label = {
                        Text(
                            String.format(Locale.US, "%.1f BPM • %s", track!!.bpm, track.keyLabel),
                            style = MaterialTheme.typography.labelSmall
                        )
                    }
                )
            }
            if (!track?.source.isNullOrBlank()) {
                AssistChip(
                    onClick = {},
                    label = { Text("Src: ${track!!.source}", style = MaterialTheme.typography.labelSmall) }
                )
            }
            if (nowPlaying.autodjEnabled) {
                AssistChip(
                    onClick = {},
                    label = {
                        Text(
                            if (nowPlaying.musicSquareEnabled) "AutoDJ + Mood" else "AutoDJ ON",
                            color = MaterialTheme.colorScheme.primary,
                            style = MaterialTheme.typography.labelSmall
                        )
                    }
                )
            }
            if (nowPlaying.muteLocalSpeakers) {
                AssistChip(
                    onClick = {},
                    label = { Text("Host Spk Muted", style = MaterialTheme.typography.labelSmall) }
                )
            }
        }

        // Host Progress & Seek Bar (with AutoDJ planned Cue-Out marker when AutoDJ is enabled)
        val hasCueOutMarker = nowPlaying.autodjEnabled &&
            nowPlaying.autodjHasPlan &&
            nowPlaying.autodjOutCueSec > 0.0 &&
            duration > 0.5 &&
            nowPlaying.autodjOutCueSec <= duration
        val cueOutFrac = if (hasCueOutMarker) {
            (nowPlaying.autodjOutCueSec / duration).toFloat().coerceIn(0f, 1f)
        } else {
            -1f
        }

        Column(modifier = Modifier.fillMaxWidth()) {
            Box(modifier = Modifier.fillMaxWidth()) {
                Slider(
                    value = shownFrac,
                    onValueChange = {
                        if (canControl && duration > 0.0) {
                            draggingSeek = true
                            dragSeekFrac = it
                        }
                    },
                    onValueChangeFinished = {
                        if (draggingSeek && canControl && duration > 0.0) {
                            onHostSeek(dragSeekFrac * duration)
                        }
                        draggingSeek = false
                    },
                    enabled = canControl && duration > 0.0,
                    modifier = Modifier.fillMaxWidth()
                )
                if (hasCueOutMarker && cueOutFrac in 0f..1f) {
                    Canvas(
                        modifier = Modifier
                            .matchParentSize()
                            .padding(horizontal = 10.dp)
                    ) {
                        val x = size.width * cueOutFrac
                        val midY = size.height / 2f
                        // Vertical amber Cue-Out tick across slider track + small downward pointer above
                        drawLine(
                            color = XcColors.AmberWarn,
                            start = Offset(x, midY - 12.dp.toPx()),
                            end = Offset(x, midY + 12.dp.toPx()),
                            strokeWidth = 2.5.dp.toPx()
                        )
                        val tri = Path().apply {
                            moveTo(x, midY - 11.dp.toPx())
                            lineTo(x - 4.5.dp.toPx(), midY - 17.dp.toPx())
                            lineTo(x + 4.5.dp.toPx(), midY - 17.dp.toPx())
                            close()
                        }
                        drawPath(path = tri, color = XcColors.AmberWarn)
                    }
                }
            }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 4.dp),
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = RadioJsonParsers.formatDuration(shownElapsed),
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                Text(
                    text = nowPlaying.playbackStatus.uppercase(Locale.US),
                    style = MaterialTheme.typography.labelSmall,
                    fontWeight = FontWeight.SemiBold,
                    color = if (nowPlaying.playbackStatus == "playing") XcColors.EmeraldOk
                    else MaterialTheme.colorScheme.onSurfaceVariant
                )
                Text(
                    text = RadioJsonParsers.formatDuration(duration),
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }

            if (nowPlaying.autodjEnabled && (hasCueOutMarker || nowPlaying.autodjTransitionActive || nowPlaying.autodjNextTrack != null)) {
                Spacer(Modifier.height(6.dp))
                Surface(
                    modifier = Modifier.fillMaxWidth(),
                    shape = RoundedCornerShape(8.dp),
                    color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.65f)
                ) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 10.dp, vertical = 6.dp),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        val cueLabel = when {
                            nowPlaying.autodjTransitionActive ->
                                "Mixing (${(nowPlaying.autodjTransitionProgress * 100f).toInt()}%)"
                            hasCueOutMarker -> {
                                val rem = (nowPlaying.autodjOutCueSec - shownElapsed).coerceAtLeast(0.0)
                                val cueFmt = RadioJsonParsers.formatDuration(nowPlaying.autodjOutCueSec)
                                if (rem > 0.5) "Cue-Out $cueFmt (in ${RadioJsonParsers.formatDuration(rem)})"
                                else "Cue-Out $cueFmt"
                            }
                            else -> "AutoDJ Active"
                        }
                        Text(
                            text = cueLabel,
                            style = MaterialTheme.typography.labelSmall,
                            fontWeight = FontWeight.SemiBold,
                            color = XcColors.AmberWarn
                        )
                        nowPlaying.autodjNextTrack?.let { nextTrk ->
                            Text(
                                text = "Next: ${nextTrk.displayTitle}",
                                style = MaterialTheme.typography.labelSmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                                modifier = Modifier.padding(start = 8.dp)
                            )
                        }
                    }
                }
            }
        }

        // Host PC Remote Transport Card (clearly labeled distinct from Phone Audio Listen Strip!)
        Card(
            modifier = Modifier.fillMaxWidth(),
            colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
            shape = RoundedCornerShape(14.dp)
        ) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 12.dp, vertical = 12.dp),
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(
                        text = if (canControl) "Host PC Playback Remote" else "Host PC Playback (Listen-Only)",
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    if (canDownloadTrack) {
                        IconButton(
                            onClick = { track?.let(onDownloadCurrent) },
                            modifier = Modifier.size(30.dp)
                        ) {
                            Icon(
                                Icons.Filled.Download,
                                contentDescription = "Download track",
                                tint = MaterialTheme.colorScheme.primary,
                                modifier = Modifier.size(18.dp)
                            )
                        }
                    }
                }

                Spacer(Modifier.height(8.dp))

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceEvenly,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    IconButton(onClick = onToggleShuffle, enabled = canControl) {
                        Icon(
                            Icons.Filled.Shuffle,
                            contentDescription = "Shuffle",
                            tint = if (nowPlaying.shuffle) MaterialTheme.colorScheme.primary
                            else MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                    IconButton(onClick = { onHostAction("prev") }, enabled = canControl) {
                        Icon(Icons.Filled.SkipPrevious, contentDescription = "Previous", modifier = Modifier.size(30.dp))
                    }
                    FilledIconButton(
                        onClick = { onHostAction("toggle") },
                        enabled = canControl,
                        modifier = Modifier
                            .size(54.dp)
                            .clip(CircleShape),
                        colors = IconButtonDefaults.filledIconButtonColors(
                            containerColor = MaterialTheme.colorScheme.primary,
                            contentColor = MaterialTheme.colorScheme.onPrimary
                        )
                    ) {
                        Icon(
                            imageVector = if (nowPlaying.playbackStatus == "playing") Icons.Filled.Pause else Icons.Filled.PlayArrow,
                            contentDescription = "Play/Pause Host",
                            modifier = Modifier.size(30.dp)
                        )
                    }
                    IconButton(onClick = { onHostAction("stop") }, enabled = canControl) {
                        Icon(Icons.Filled.Stop, contentDescription = "Stop Host", modifier = Modifier.size(26.dp))
                    }
                    IconButton(onClick = { onHostAction("next") }, enabled = canControl) {
                        Icon(Icons.Filled.SkipNext, contentDescription = "Next", modifier = Modifier.size(30.dp))
                    }
                    IconButton(onClick = onCycleRepeat, enabled = canControl) {
                        Icon(
                            imageVector = if (nowPlaying.repeatMode == "one") Icons.Filled.RepeatOne else Icons.Filled.Repeat,
                            contentDescription = "Repeat",
                            tint = if (nowPlaying.repeatMode != "off") MaterialTheme.colorScheme.primary
                            else MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
            }
        }
    }
}
