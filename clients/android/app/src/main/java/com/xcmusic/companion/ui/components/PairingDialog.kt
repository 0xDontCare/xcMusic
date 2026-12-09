package com.xcmusic.companion.ui.components

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.QrCodeScanner
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Tab
import androidx.compose.material3.TabRow
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import com.xcmusic.companion.data.PairingUriParser
import com.xcmusic.companion.data.ParsedPairingUri
import com.xcmusic.companion.ui.RadioViewModel

@Composable
fun PairingDialog(
    initialPrefill: ParsedPairingUri? = null,
    busy: Boolean,
    errorMsg: String,
    onPairUser: (url: String, code: String, fp: String, deviceName: String) -> Unit,
    onConnectGuest: (url: String, fp: String) -> Unit,
    onDismiss: () -> Unit
) {
    var modeTab by remember { mutableIntStateOf(0) } // 0 = Pair User (QR/Code), 1 = Guest Listen-Only
    var serverUrl by remember { mutableStateOf(initialPrefill?.baseUrl ?: "http://") }
    var pairingCode by remember { mutableStateOf(initialPrefill?.code ?: "") }
    var certFp by remember { mutableStateOf(initialPrefill?.certFingerprint ?: "") }
    var deviceName by remember { mutableStateOf(RadioViewModel.defaultDeviceName()) }
    var showScanner by remember { mutableStateOf(false) }

    LaunchedEffect(initialPrefill) {
        if (initialPrefill != null) {
            modeTab = 0
            serverUrl = initialPrefill.baseUrl
            pairingCode = initialPrefill.code
            certFp = initialPrefill.certFingerprint
        }
    }

    if (showScanner) {
        QrScannerDialog(
            onQrScanned = { raw ->
                showScanner = false
                val parsed = PairingUriParser.parse(raw)
                if (parsed != null) {
                    modeTab = 0
                    serverUrl = parsed.baseUrl
                    pairingCode = parsed.code
                    certFp = parsed.certFingerprint
                    onPairUser(parsed.baseUrl, parsed.code, parsed.certFingerprint, deviceName)
                } else if (raw.startsWith("http://", ignoreCase = true) ||
                    raw.startsWith("https://", ignoreCase = true)
                ) {
                    serverUrl = raw.trim()
                }
            },
            onDismiss = { showScanner = false }
        )
    }

    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        title = { Text("Connect to xcMusic Radio") },
        text = {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                TabRow(selectedTabIndex = modeTab) {
                    Tab(
                        selected = modeTab == 0,
                        onClick = { modeTab = 0 },
                        text = { Text("Pair Device") }
                    )
                    Tab(
                        selected = modeTab == 1,
                        onClick = { modeTab = 1 },
                        text = { Text("Public Guest") }
                    )
                }

                if (modeTab == 0) {
                    FilledTonalButton(
                        onClick = { showScanner = true },
                        enabled = !busy,
                        modifier = Modifier.fillMaxWidth()
                    ) {
                        Icon(Icons.Filled.QrCodeScanner, contentDescription = null)
                        Spacer(Modifier.width(8.dp))
                        Text("Scan Pairing QR Code")
                    }
                }

                OutlinedTextField(
                    value = serverUrl,
                    onValueChange = { serverUrl = it },
                    label = { Text("Host URL") },
                    placeholder = { Text("http://192.168.1.42:42880") },
                    singleLine = true,
                    enabled = !busy,
                    modifier = Modifier.fillMaxWidth()
                )

                if (modeTab == 0) {
                    OutlinedTextField(
                        value = pairingCode,
                        onValueChange = { pairingCode = it.uppercase() },
                        label = { Text("One-Time Pairing Code") },
                        placeholder = { Text("XXXX-XXXX") },
                        singleLine = true,
                        enabled = !busy,
                        modifier = Modifier.fillMaxWidth()
                    )

                    OutlinedTextField(
                        value = deviceName,
                        onValueChange = { deviceName = it },
                        label = { Text("Device Label") },
                        singleLine = true,
                        enabled = !busy,
                        modifier = Modifier.fillMaxWidth()
                    )
                } else {
                    Text(
                        text = "Listen-only mode connects to a Public xcMusic stream without creating a user session (remote controls & library browsing require pairing).",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }

                if (serverUrl.startsWith("https://", ignoreCase = true) || certFp.isNotBlank()) {
                    OutlinedTextField(
                        value = certFp,
                        onValueChange = { certFp = it },
                        label = { Text("TLS SHA-256 Pin (self-signed only, optional)") },
                        placeholder = { Text("64-hex fingerprint (auto-filled by QR)") },
                        singleLine = true,
                        enabled = !busy,
                        textStyle = MaterialTheme.typography.bodySmall.copy(fontFamily = FontFamily.Monospace),
                        modifier = Modifier.fillMaxWidth()
                    )
                }

                if (errorMsg.isNotBlank()) {
                    Text(
                        text = errorMsg,
                        color = MaterialTheme.colorScheme.error,
                        style = MaterialTheme.typography.bodySmall
                    )
                }
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    if (modeTab == 0) {
                        onPairUser(serverUrl, pairingCode, certFp, deviceName)
                    } else {
                        onConnectGuest(serverUrl, certFp)
                    }
                },
                enabled = !busy
            ) {
                if (busy) {
                    CircularProgressIndicator(modifier = Modifier.size(18.dp), strokeWidth = 2.dp)
                    Spacer(Modifier.width(8.dp))
                }
                Text(if (modeTab == 0) "Pair" else "Connect")
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss, enabled = !busy) {
                Text("Cancel")
            }
        }
    )
}
