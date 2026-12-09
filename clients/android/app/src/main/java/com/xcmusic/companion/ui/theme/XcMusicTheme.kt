package com.xcmusic.companion.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import com.xcmusic.companion.data.ThemeMode

// xcMusic Classic Dark palette matching desktop themes/classic_dark.theme
object XcColors {
    val DarkBg = Color(0xFF0D1117)
    val DarkSurface = Color(0xFF151C26)
    val DarkSurfaceVariant = Color(0xFF1E2836)
    val DarkBorder = Color(0xFF2B374A)
    val TealPrimary = Color(0xFF00D4C0)
    val TealDark = Color(0xFF009688)
    val CyanSecondary = Color(0xFF38BDF8)
    val LiveRed = Color(0xFFE5484D)
    val AmberWarn = Color(0xFFF59E0B)
    val EmeraldOk = Color(0xFF22C55E)

    val LightBg = Color(0xFFF4F6F9)
    val LightSurface = Color(0xFFFFFFFF)
    val LightSurfaceVariant = Color(0xFFE9EEF5)
}

private val XcDarkColorScheme = darkColorScheme(
    primary = XcColors.TealPrimary,
    onPrimary = Color(0xFF04221F),
    primaryContainer = Color(0xFF0E3B37),
    onPrimaryContainer = Color(0xFF9BF6EC),
    secondary = XcColors.CyanSecondary,
    onSecondary = Color(0xFF052030),
    secondaryContainer = Color(0xFF163247),
    onSecondaryContainer = Color(0xFFBFE9FF),
    tertiary = XcColors.EmeraldOk,
    background = XcColors.DarkBg,
    onBackground = Color(0xFFE8EEF8),
    surface = XcColors.DarkSurface,
    onSurface = Color(0xFFE8EEF8),
    surfaceVariant = XcColors.DarkSurfaceVariant,
    onSurfaceVariant = Color(0xFF96A7C0),
    outline = XcColors.DarkBorder,
    error = XcColors.LiveRed,
    onError = Color.White
)

private val XcLightColorScheme = lightColorScheme(
    primary = XcColors.TealDark,
    onPrimary = Color.White,
    primaryContainer = Color(0xFFD1F5F0),
    onPrimaryContainer = Color(0xFF063732),
    secondary = Color(0xFF0284C7),
    onSecondary = Color.White,
    secondaryContainer = Color(0xFFD8F0FE),
    onSecondaryContainer = Color(0xFF082F49),
    tertiary = Color(0xFF16A34A),
    background = XcColors.LightBg,
    onBackground = Color(0xFF111827),
    surface = XcColors.LightSurface,
    onSurface = Color(0xFF111827),
    surfaceVariant = XcColors.LightSurfaceVariant,
    onSurfaceVariant = Color(0xFF4B5A70),
    outline = Color(0xFFCBD5E1),
    error = Color(0xFFDC2626),
    onError = Color.White
)

@Composable
fun XcMusicTheme(
    themeMode: ThemeMode,
    content: @Composable () -> Unit
) {
    val useDark = when (themeMode) {
        ThemeMode.DARK -> true
        ThemeMode.LIGHT -> false
        ThemeMode.SYSTEM -> isSystemInDarkTheme()
    }
    MaterialTheme(
        colorScheme = if (useDark) XcDarkColorScheme else XcLightColorScheme,
        content = content
    )
}
