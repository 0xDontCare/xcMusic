package com.xcmusic.companion.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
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
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.SkipNext
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.xcmusic.companion.data.NowPlayingState
import com.xcmusic.companion.data.RadioJsonParsers
import com.xcmusic.companion.data.ServerProfile
import com.xcmusic.companion.ui.theme.XcColors
import java.util.Locale

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun AutoDjScreen(
    profile: ServerProfile?,
    nowPlaying: NowPlayingState,
    onSetAutoDjEnabled: (Boolean) -> Unit,
    onSetAutoDjSource: (Int) -> Unit,
    onSetAutoDjAllowFx: (Boolean) -> Unit,
    onSetMusicSquareEnabled: (Boolean) -> Unit,
    onUpdateMusicSquare: (valence: Float, arousal: Float, sharpness: Float, immediate: Boolean) -> Unit,
    modifier: Modifier = Modifier
) {
    val canControl = profile?.canControl == true

    Column(
        modifier = modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 14.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        // AutoDJ Engine Control Card
        Card(
            modifier = Modifier.fillMaxWidth(),
            colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
            shape = RoundedCornerShape(14.dp)
        ) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            text = "Classical DSP AutoDJ (T1–T10)",
                            style = MaterialTheme.typography.titleMedium,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = when {
                                nowPlaying.autodjEnabled ->
                                    nowPlaying.autodjActiveTemplate.ifBlank { "Active on host" }
                                nowPlaying.autodjPoolReady -> "Mix pool ready on host"
                                else -> nowPlaying.autodjBlockReason.ifBlank { "Pool requires MIR analysis on host" }
                            },
                            style = MaterialTheme.typography.bodySmall,
                            color = if (nowPlaying.autodjEnabled) MaterialTheme.colorScheme.primary
                            else MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                    Switch(
                        checked = nowPlaying.autodjEnabled,
                        onCheckedChange = { onSetAutoDjEnabled(it) },
                        enabled = canControl && (nowPlaying.autodjEnabled || nowPlaying.autodjPoolReady)
                    )
                }

                Text(
                    text = "Mix Pool Source",
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                val sources = listOf("Current Queue", "Entire Library", "Active Filter")
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    sources.forEachIndexed { idx, label ->
                        FilterChip(
                            selected = nowPlaying.autodjSourceIdx == idx,
                            onClick = { onSetAutoDjSource(idx) },
                            enabled = canControl,
                            label = { Text(label, style = MaterialTheme.typography.labelSmall) }
                        )
                    }
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            text = "Allow FX Transitions (T7–T10)",
                            style = MaterialTheme.typography.bodyMedium
                        )
                        Text(
                            text = "Vinyl Brake, Backspin, Micro-Loop Riser & Transient Chop",
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                    Switch(
                        checked = nowPlaying.autodjAllowFx,
                        onCheckedChange = { onSetAutoDjAllowFx(it) },
                        enabled = canControl
                    )
                }
            }
        }

        // Upcoming AutoDJ Track & Planned Transition Card (shown when AutoDJ is enabled)
        if (nowPlaying.autodjEnabled) {
            val nextTrack = nowPlaying.autodjNextTrack
            val plannedTpl = nowPlaying.autodjPlannedTemplate
                .ifBlank { nowPlaying.autodjActiveTemplate }
            Card(
                modifier = Modifier.fillMaxWidth(),
                colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
                border = BorderStroke(
                    width = 1.dp,
                    color = if (nowPlaying.autodjTransitionActive) XcColors.AmberWarn.copy(alpha = 0.75f)
                    else MaterialTheme.colorScheme.primary.copy(alpha = 0.4f)
                ),
                shape = RoundedCornerShape(14.dp)
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(14.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Icon(
                                Icons.Filled.SkipNext,
                                contentDescription = null,
                                tint = if (nowPlaying.autodjTransitionActive) XcColors.AmberWarn
                                else MaterialTheme.colorScheme.primary,
                                modifier = Modifier.size(18.dp)
                            )
                            Spacer(Modifier.width(6.dp))
                            Text(
                                text = if (nowPlaying.autodjTransitionActive) {
                                    "Mixing Into Deck B (${(nowPlaying.autodjTransitionProgress * 100f).toInt()}%)"
                                } else {
                                    "Up Next in AutoDJ"
                                },
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.Bold,
                                color = if (nowPlaying.autodjTransitionActive) XcColors.AmberWarn
                                else MaterialTheme.colorScheme.primary
                            )
                        }
                        if (nowPlaying.autodjOverlapBars > 0) {
                            Text(
                                text = "${nowPlaying.autodjOverlapBars} bars",
                                style = MaterialTheme.typography.labelSmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant
                            )
                        }
                    }

                    if (nowPlaying.autodjTransitionActive) {
                        LinearProgressIndicator(
                            progress = { nowPlaying.autodjTransitionProgress.coerceIn(0f, 1f) },
                            modifier = Modifier.fillMaxWidth()
                        )
                    }

                    if (nextTrack != null) {
                        Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                            Text(
                                text = nextTrack.displayTitle,
                                style = MaterialTheme.typography.bodyLarge,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                            Text(
                                text = buildString {
                                    append(nextTrack.displayArtist)
                                    if (nextTrack.album.isNotBlank()) append(" • ${nextTrack.album}")
                                },
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                        }

                        FlowRow(
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                            verticalArrangement = Arrangement.spacedBy(4.dp)
                        ) {
                            if (plannedTpl.isNotBlank()) {
                                AssistChip(
                                    onClick = {},
                                    label = {
                                        Text(
                                            plannedTpl,
                                            style = MaterialTheme.typography.labelSmall,
                                            color = MaterialTheme.colorScheme.primary
                                        )
                                    }
                                )
                            }
                            if (nextTrack.bpm > 1.0) {
                                AssistChip(
                                    onClick = {},
                                    label = {
                                        Text(
                                            String.format(Locale.US, "%.1f BPM %s", nextTrack.bpm, nextTrack.keyLabel).trim(),
                                            style = MaterialTheme.typography.labelSmall
                                        )
                                    }
                                )
                            }
                            if (nowPlaying.autodjOutCueSec > 0.0) {
                                AssistChip(
                                    onClick = {},
                                    label = {
                                        Text(
                                            "Cue-Out ${RadioJsonParsers.formatDuration(nowPlaying.autodjOutCueSec)} → In ${RadioJsonParsers.formatDuration(nowPlaying.autodjInCueSec)}",
                                            style = MaterialTheme.typography.labelSmall,
                                            color = XcColors.AmberWarn
                                        )
                                    }
                                )
                            }
                        }
                    } else {
                        Text(
                            text = if (plannedTpl.isNotBlank()) {
                                "Planned transition: $plannedTpl — selecting next track..."
                            } else {
                                "Computing next AutoDJ transition plan on host..."
                            },
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
            }
        }

        // Interactive 2D Music Squares Touch Pad
        Card(
            modifier = Modifier.fillMaxWidth(),
            colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface),
            shape = RoundedCornerShape(14.dp)
        ) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            text = "Music Squares 2D Mood Pad",
                            style = MaterialTheme.typography.titleMedium,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            text = String.format(
                                Locale.US,
                                "Valence %.2f • Arousal %.2f • Sharpness %.2f",
                                nowPlaying.musicSquareValence,
                                nowPlaying.musicSquareArousal,
                                nowPlaying.musicSquareSharpness
                            ),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                    Switch(
                        checked = nowPlaying.musicSquareEnabled,
                        onCheckedChange = { onSetMusicSquareEnabled(it) },
                        enabled = canControl
                    )
                }

                MusicSquaresPad(
                    valence = nowPlaying.musicSquareValence,
                    arousal = nowPlaying.musicSquareArousal,
                    sharpness = nowPlaying.musicSquareSharpness,
                    enabled = canControl,
                    active = nowPlaying.musicSquareEnabled,
                    onTargetChanged = { v, a, immediate ->
                        onUpdateMusicSquare(v, a, nowPlaying.musicSquareSharpness, immediate)
                    }
                )

                Column(modifier = Modifier.fillMaxWidth()) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Text("Mood Focus Sharpness", style = MaterialTheme.typography.labelMedium)
                        Text(
                            text = "${(nowPlaying.musicSquareSharpness * 100).toInt()}%",
                            style = MaterialTheme.typography.labelMedium,
                            color = MaterialTheme.colorScheme.primary
                        )
                    }
                    Slider(
                        value = nowPlaying.musicSquareSharpness,
                        onValueChange = { s ->
                            onUpdateMusicSquare(
                                nowPlaying.musicSquareValence,
                                nowPlaying.musicSquareArousal,
                                s,
                                false
                            )
                        },
                        onValueChangeFinished = {
                            onUpdateMusicSquare(
                                nowPlaying.musicSquareValence,
                                nowPlaying.musicSquareArousal,
                                nowPlaying.musicSquareSharpness,
                                true
                            )
                        },
                        enabled = canControl
                    )
                }
            }
        }
        Spacer(Modifier.height(10.dp))
    }
}

@Composable
private fun MusicSquaresPad(
    valence: Float,
    arousal: Float,
    sharpness: Float,
    enabled: Boolean,
    active: Boolean,
    onTargetChanged: (valence: Float, arousal: Float, immediate: Boolean) -> Unit
) {
    val accent = if (active) XcColors.TealPrimary else Color(0xFF64748B)

    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .aspectRatio(1.15f)
            .clip(RoundedCornerShape(12.dp)),
        color = Color(0xFF0B1018)
    ) {
        Box(modifier = Modifier.fillMaxSize()) {
            Canvas(
                modifier = Modifier
                    .fillMaxSize()
                    .pointerInput(enabled) {
                        if (!enabled) return@pointerInput
                        detectTapGestures { offset ->
                            val v = (offset.x / size.width).coerceIn(0f, 1f)
                            val a = (1f - offset.y / size.height).coerceIn(0f, 1f)
                            onTargetChanged(v, a, true)
                        }
                    }
                    .pointerInput(enabled) {
                        if (!enabled) return@pointerInput
                        detectDragGestures(
                            onDragEnd = { onTargetChanged(valence, arousal, true) }
                        ) { change, _ ->
                            change.consume()
                            val v = (change.position.x / size.width).coerceIn(0f, 1f)
                            val a = (1f - change.position.y / size.height).coerceIn(0f, 1f)
                            onTargetChanged(v, a, false)
                        }
                    }
            ) {
                // Subtle 4-quadrant mood backdrop gradient
                drawRect(
                    brush = Brush.linearGradient(
                        colors = listOf(
                            Color(0xFF3A1D3B).copy(alpha = 0.45f), // Intense/Dark (top-left)
                            Color(0xFF102A3A).copy(alpha = 0.55f),
                            Color(0xFF0E3D38).copy(alpha = 0.55f)  // Chill/Bright (bottom-right)
                        )
                    )
                )

                // Grid lines & center axes
                val gridColor = Color.White.copy(alpha = 0.12f)
                for (i in 1..3) {
                    val x = size.width * (i / 4f)
                    val y = size.height * (i / 4f)
                    drawLine(gridColor, Offset(x, 0f), Offset(x, size.height), strokeWidth = if (i == 2) 2f else 1f)
                    drawLine(gridColor, Offset(0f, y), Offset(size.width, y), strokeWidth = if (i == 2) 2f else 1f)
                }

                // Target position & Gaussian sharpness halo
                val cx = valence.coerceIn(0f, 1f) * size.width
                val cy = (1f - arousal.coerceIn(0f, 1f)) * size.height
                val radius = size.minDimension * (0.44f - sharpness.coerceIn(0f, 1f) * 0.32f)

                drawCircle(
                    color = accent.copy(alpha = 0.18f),
                    radius = radius,
                    center = Offset(cx, cy)
                )
                drawCircle(
                    color = accent.copy(alpha = 0.70f),
                    radius = radius,
                    center = Offset(cx, cy),
                    style = Stroke(width = 2.dp.toPx())
                )
                drawLine(accent.copy(alpha = 0.5f), Offset(cx, 0f), Offset(cx, size.height), strokeWidth = 1f)
                drawLine(accent.copy(alpha = 0.5f), Offset(0f, cy), Offset(size.width, cy), strokeWidth = 1f)
                drawCircle(color = accent, radius = 8.dp.toPx(), center = Offset(cx, cy))
                drawCircle(color = Color.White, radius = 3.dp.toPx(), center = Offset(cx, cy))
            }

            // Corner quadrant labels matching desktop Music Squares
            Text(
                text = "Intense / Dark",
                style = MaterialTheme.typography.labelSmall,
                color = Color.White.copy(alpha = 0.65f),
                modifier = Modifier
                    .align(Alignment.TopStart)
                    .padding(horizontal = 12.dp, vertical = 10.dp)
            )
            Text(
                text = "Euphoric / Peak",
                style = MaterialTheme.typography.labelSmall,
                color = Color.White.copy(alpha = 0.65f),
                modifier = Modifier
                    .align(Alignment.TopEnd)
                    .padding(horizontal = 12.dp, vertical = 10.dp)
            )
            Text(
                text = "Melancholic / Deep",
                style = MaterialTheme.typography.labelSmall,
                color = Color.White.copy(alpha = 0.65f),
                modifier = Modifier
                    .align(Alignment.BottomStart)
                    .padding(horizontal = 12.dp, vertical = 10.dp)
            )
            Text(
                text = "Warm / Chill",
                style = MaterialTheme.typography.labelSmall,
                color = Color.White.copy(alpha = 0.65f),
                modifier = Modifier
                    .align(Alignment.BottomEnd)
                    .padding(horizontal = 12.dp, vertical = 10.dp)
            )
        }
    }
}
