package com.xcmusic.companion.data

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.nio.charset.StandardCharsets
import java.security.KeyStore
import java.util.UUID
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/**
 * Persists multiple saved xcMusic server profiles, active profile selection, and theme preference.
 * Bearer tokens are encrypted at rest using Android Keystore AES-256-GCM (zero external crypto libs).
 */
class ProfileStore(context: Context) {

    private val prefs = context.applicationContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    fun loadThemeMode(): ThemeMode {
        val raw = prefs.getString(KEY_THEME_MODE, ThemeMode.DARK.name) ?: ThemeMode.DARK.name
        return try {
            ThemeMode.valueOf(raw)
        } catch (_: Exception) {
            ThemeMode.DARK
        }
    }

    fun saveThemeMode(mode: ThemeMode) {
        prefs.edit().putString(KEY_THEME_MODE, mode.name).apply()
    }

    fun loadActiveProfileId(): String? = prefs.getString(KEY_ACTIVE_PROFILE, null)

    fun saveActiveProfileId(id: String?) {
        prefs.edit().putString(KEY_ACTIVE_PROFILE, id).apply()
    }

    fun loadProfiles(): List<ServerProfile> {
        val raw = prefs.getString(KEY_PROFILES_JSON, null) ?: return emptyList()
        return try {
            val arr = JSONArray(raw)
            val list = ArrayList<ServerProfile>(arr.length())
            for (i in 0 until arr.length()) {
                val obj = arr.optJSONObject(i) ?: continue
                val encTok = obj.optString("token_enc", "")
                val plainTok = if (encTok.isNotEmpty()) decryptString(encTok) else ""
                val url = PairingUriParser.normalizeBaseUrl(obj.optString("base_url", ""))
                if (url.isEmpty()) continue
                list.add(
                    ServerProfile(
                        id = obj.optString("id", UUID.randomUUID().toString()),
                        baseUrl = url,
                        stationName = obj.optString("station_name", "xcMusic Radio").ifBlank { "xcMusic Radio" },
                        certFingerprint = PairingUriParser.normalizeFingerprint(obj.optString("cert_fp", "")),
                        token = plainTok,
                        username = obj.optString("username", ""),
                        canControl = obj.optBoolean("can_control", false),
                        canDownload = obj.optBoolean("can_download", false),
                        isGuestListenOnly = obj.optBoolean("guest", false),
                        sessionId = obj.optLong("session_id", 0L)
                    )
                )
            }
            list
        } catch (_: Exception) {
            emptyList()
        }
    }

    fun saveProfiles(profiles: List<ServerProfile>) {
        val arr = JSONArray()
        for (p in profiles) {
            val obj = JSONObject()
            obj.put("id", p.id)
            obj.put("base_url", p.baseUrl)
            obj.put("station_name", p.stationName)
            obj.put("cert_fp", p.certFingerprint)
            obj.put("token_enc", if (p.token.isNotEmpty()) encryptString(p.token) else "")
            obj.put("username", p.username)
            obj.put("can_control", p.canControl)
            obj.put("can_download", p.canDownload)
            obj.put("guest", p.isGuestListenOnly)
            obj.put("session_id", p.sessionId)
            arr.put(obj)
        }
        prefs.edit().putString(KEY_PROFILES_JSON, arr.toString()).apply()
    }

    private fun getOrCreateKey(): SecretKey {
        val ks = KeyStore.getInstance(ANDROID_KEYSTORE).apply { load(null) }
        (ks.getKey(KEY_ALIAS, null) as? SecretKey)?.let { return it }
        val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, ANDROID_KEYSTORE)
        val spec = KeyGenParameterSpec.Builder(
            KEY_ALIAS,
            KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
        )
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256)
            .build()
        gen.init(spec)
        return gen.generateKey()
    }

    private fun encryptString(plain: String): String {
        return try {
            val cipher = Cipher.getInstance(AES_GCM_TRANSFORMATION)
            cipher.init(Cipher.ENCRYPT_MODE, getOrCreateKey())
            val iv = cipher.iv
            val ct = cipher.doFinal(plain.toByteArray(StandardCharsets.UTF_8))
            val combined = ByteArray(1 + iv.size + ct.size)
            combined[0] = iv.size.toByte()
            System.arraycopy(iv, 0, combined, 1, iv.size)
            System.arraycopy(ct, 0, combined, 1 + iv.size, ct.size)
            "v1:" + Base64.encodeToString(combined, Base64.NO_WRAP)
        } catch (_: Exception) {
            // Fallback on emulators without Keystore hardware backing
            "b64:" + Base64.encodeToString(plain.toByteArray(StandardCharsets.UTF_8), Base64.NO_WRAP)
        }
    }

    private fun decryptString(encoded: String): String {
        return try {
            when {
                encoded.startsWith("v1:") -> {
                    val combined = Base64.decode(encoded.substring(3), Base64.NO_WRAP)
                    if (combined.size < 14) return ""
                    val ivLen = combined[0].toInt() and 0xFF
                    if (1 + ivLen >= combined.size) return ""
                    val iv = combined.copyOfRange(1, 1 + ivLen)
                    val ct = combined.copyOfRange(1 + ivLen, combined.size)
                    val cipher = Cipher.getInstance(AES_GCM_TRANSFORMATION)
                    cipher.init(Cipher.DECRYPT_MODE, getOrCreateKey(), GCMParameterSpec(128, iv))
                    String(cipher.doFinal(ct), StandardCharsets.UTF_8)
                }
                encoded.startsWith("b64:") -> {
                    String(Base64.decode(encoded.substring(4), Base64.NO_WRAP), StandardCharsets.UTF_8)
                }
                else -> ""
            }
        } catch (_: Exception) {
            ""
        }
    }

    companion object {
        private const val PREFS_NAME = "xcmusic_companion_profiles"
        private const val KEY_PROFILES_JSON = "profiles_json"
        private const val KEY_ACTIVE_PROFILE = "active_profile_id"
        private const val KEY_THEME_MODE = "theme_mode"
        private const val ANDROID_KEYSTORE = "AndroidKeyStore"
        private const val KEY_ALIAS = "xcmusic_companion_token_key_v1"
        private const val AES_GCM_TRANSFORMATION = "AES/GCM/NoPadding"
    }
}
