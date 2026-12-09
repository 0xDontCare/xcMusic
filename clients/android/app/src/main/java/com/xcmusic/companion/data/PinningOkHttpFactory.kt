package com.xcmusic.companion.data

import okhttp3.OkHttpClient
import java.security.MessageDigest
import java.security.SecureRandom
import java.security.cert.CertificateException
import java.security.cert.X509Certificate
import java.util.Locale
import java.util.concurrent.TimeUnit
import javax.net.ssl.HostnameVerifier
import javax.net.ssl.SSLContext
import javax.net.ssl.X509TrustManager

/**
 * Builds OkHttpClient instances supporting all three xcMusic Live Radio transport modes:
 *  1. Plain HTTP (LAN or Reverse Proxy)
 *  2. CA-trusted HTTPS (Caddy, Nginx, Let's Encrypt, Cloudflare Tunnel, Tailscale)
 *  3. Direct Self-Signed HTTPS pinned strictly by 64-hex SHA-256 leaf cert fingerprint (`fp=` in QR)
 */
object PinningOkHttpFactory {

    fun sha256Hex(cert: X509Certificate): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(cert.encoded)
        val sb = StringBuilder(digest.size * 2)
        for (b in digest) {
            sb.append(String.format(Locale.US, "%02x", b.toInt() and 0xFF))
        }
        return sb.toString()
    }

    private fun constantTimeEquals(a: String, b: String): Boolean {
        if (a.length != b.length) return false
        var diff = 0
        for (i in a.indices) {
            diff = diff or (a[i].code xor b[i].code)
        }
        return diff == 0
    }

    fun createClient(
        pinnedSha256Hex: String = "",
        connectTimeoutSec: Long = 8L,
        readTimeoutSec: Long = 20L,
        writeTimeoutSec: Long = 15L
    ): OkHttpClient {
        val builder = OkHttpClient.Builder()
            .connectTimeout(connectTimeoutSec, TimeUnit.SECONDS)
            .readTimeout(readTimeoutSec, TimeUnit.SECONDS)
            .writeTimeout(writeTimeoutSec, TimeUnit.SECONDS)
            .retryOnConnectionFailure(true)

        val normPin = PairingUriParser.normalizeFingerprint(pinnedSha256Hex)
        if (normPin.isNotEmpty()) {
            val pinTrustManager = object : X509TrustManager {
                override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) = Unit

                override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                    val leaf = chain?.firstOrNull()
                        ?: throw CertificateException("Server presented no X.509 certificate")
                    val actual = sha256Hex(leaf)
                    if (!constantTimeEquals(actual, normPin)) {
                        throw CertificateException(
                            "TLS certificate fingerprint mismatch! Expected ${normPin.take(16)}..., got ${actual.take(16)}..."
                        )
                    }
                }

                override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
            }

            val sslContext = SSLContext.getInstance("TLS")
            sslContext.init(null, arrayOf(pinTrustManager), SecureRandom())
            builder.sslSocketFactory(sslContext.socketFactory, pinTrustManager)

            // When strictly pinned to an explicit 256-bit leaf X.509 certificate fingerprint (TOFU),
            // verify the session's peer leaf certificate directly so LAN IP hosts (e.g. 192.168.x.y)
            // connect securely without requiring a public DNS CA SAN.
            builder.hostnameVerifier(HostnameVerifier { _, session ->
                try {
                    val leaf = session.peerCertificates.firstOrNull() as? X509Certificate
                        ?: return@HostnameVerifier false
                    constantTimeEquals(sha256Hex(leaf), normPin)
                } catch (_: Exception) {
                    false
                }
            })
        }

        return builder.build()
    }
}
