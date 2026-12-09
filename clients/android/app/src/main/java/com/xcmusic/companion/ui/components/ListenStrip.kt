package com.xcmusic.companion.ui.components

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Headphones
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.xcmusic.companion.playback.PhoneAudioState
import com.xcmusic.companion.playback.PhoneAudioStatus
import com.xcmusic.companion.ui.theme.XcColors

/**
 * Persistent bottom strip controlling THIS phone's live Ogg/Opus audio playback.
 * Deliberately distinct from Host PC playback transport controls.
 */
@Composable
fun ListenStrip(
    phoneAudio: PhoneAudioState,
    stationName: String,
    bitrateKbps: Int,
    broadcasting: Boolean,
    onToggleListen: () -> Unit,
    onRejoinLive: () -> Unit,
    modifier: Modifier = Modifier
) {
    val active = phoneAudio.status != PhoneAudioStatus.STOPPED &&
        phoneAudio.status != PhoneAudioStatus.ERROR

    val dotColor = when (phoneAudio.status) {
        PhoneAudioStatus.PLAYING -> XcColors.EmeraldOk
        PhoneAudioStatus.CONNECTING, PhoneAudioStatus.BUFFERING, PhoneAudioStatus.RECONNECTING -> XcColors.AmberWarn
        PhoneAudioStatus.ERROR -> XcColors.LiveRed
        PhoneAudioStatus.STOPPED -> if (broadcasting) XcColors.LiveRed else MaterialTheme.colorScheme.outline
    }

    val statusText = when (phoneAudio.status) {
        PhoneAudioStatus.PLAYING -> "Listening live • Opus $bitrateKbps kbps"
        PhoneAudioStatus.CONNECTING -> "Connecting to live stream..."
        PhoneAudioStatus.BUFFERING -> "Buffering live edge..."
        PhoneAudioStatus.RECONNECTING -> phoneAudio.errorMessage.ifBlank { "Reconnecting live..." }
        PhoneAudioStatus.ERROR -> phoneAudio.errorMessage.ifBlank { "Stream error" }
        PhoneAudioStatus.STOPPED -> if (broadcasting) "Phone audio off • Host ON AIR" else "Host broadcast offline"
    }

    Surface(
        modifier = modifier.fillMaxWidth(),
        color = MaterialTheme.colorScheme.surfaceVariant,
        tonalElevation = 4.dp
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Row(
                modifier = Modifier.weight(1f),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Box(
                    modifier = Modifier
                        .size(10.dp)
                        .clip(CircleShape)
                        .background(dotColor)
                )
                Spacer(Modifier.width(10.dp))
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = stationName,
                        style = MaterialTheme.typography.labelLarge,
                        fontWeight = FontWeight.SemiBold,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                    Text(
                        text = statusText,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
            }

            if (active) {
                IconButton(onClick = onRejoinLive) {
                    Icon(
                        imageVector = Icons.Filled.Refresh,
                        contentDescription = "Rejoin live edge",
                        tint = MaterialTheme.colorScheme.primary
                    )
                }
            }

            FilledTonalButton(
                onClick = onToggleListen,
                enabled = broadcasting || active,
                shape = RoundedCornerShape(10.dp),
                colors = if (active) {
                    ButtonDefaults.filledTonalButtonColors(
                        containerColor = XcColors.LiveRed.copy(alpha = 0.22f),
                        contentColor = XcColors.LiveRed
                    )
                } else {
                    ButtonDefaults.filledTonalButtonColors(
                        containerColor = MaterialTheme.colorScheme.primaryContainer,
                        contentColor = MaterialTheme.colorScheme.onPrimaryContainer
                    )
                }
            ) {
                Icon(
                    imageVector = if (active) Icons.Filled.Stop else Icons.Filled.Headphones,
                    contentDescription = null,
                    modifier = Modifier.size(18.dp)
                )
                Spacer(Modifier.width(6.dp))
                Text(
                    text = if (active) "Stop Audio" else "Listen",
                    style = MaterialTheme.typography.labelMedium,
                    fontWeight = FontWeight.Bold
                )
            }
        }
    }
}
