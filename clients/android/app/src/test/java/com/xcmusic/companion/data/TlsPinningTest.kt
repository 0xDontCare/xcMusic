package com.xcmusic.companion.data

import okhttp3.Request
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.security.KeyStore
import java.security.cert.X509Certificate
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLException

class TlsPinningTest {

    private data class SelfSignedFixture(
        val sslContext: SSLContext,
        val cert: X509Certificate,
        val tempDir: File
    )

    private fun createSelfSignedCertFixture(): SelfSignedFixture {
        val tempDir = Files.createTempDirectory("xcm_tls_test").toFile()
        val ksFile = File(tempDir, "test.p12")
        val password = "changeit"

        val javaHome = System.getProperty("java.home")
        val keytool = File(javaHome, "bin/keytool").takeIf { it.isFile }?.absolutePath ?: "keytool"
        val proc = ProcessBuilder(
            keytool,
            "-genkeypair",
            "-alias", "radio",
            "-keyalg", "RSA",
            "-keysize", "2048",
            "-storetype", "PKCS12",
            "-keystore", ksFile.absolutePath,
            "-storepass", password,
            "-keypass", password,
            "-dname", "CN=127.0.0.1, O=xcMusic Test",
            "-validity", "7"
        ).redirectErrorStream(true).start()
        val output = proc.inputStream.bufferedReader().readText()
        val exitCode = proc.waitFor()
        assertEquals("keytool failed: $output", 0, exitCode)

        val ks = KeyStore.getInstance("PKCS12")
        ksFile.inputStream().use { ks.load(it, password.toCharArray()) }
        val cert = ks.getCertificate("radio") as X509Certificate

        val kmf = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm())
        kmf.init(ks, password.toCharArray())
        val sslContext = SSLContext.getInstance("TLS")
        sslContext.init(kmf.keyManagers, null, null)

        return SelfSignedFixture(sslContext, cert, tempDir)
    }

    @Test
    fun pinnedClientAcceptsMatchingFingerprintAndRejectsMismatch() {
        val fixture = createSelfSignedCertFixture()
        val server = MockWebServer()
        try {
            server.useHttps(fixture.sslContext.socketFactory, false)
            server.enqueue(MockResponse().setResponseCode(200).setBody("""{"ok":true}"""))
            server.start()

            val expectedFp = PinningOkHttpFactory.sha256Hex(fixture.cert)
            assertEquals(64, expectedFp.length)

            // 1. Matching leaf SHA-256 fingerprint must succeed against self-signed HTTPS
            val pinnedOkClient = PinningOkHttpFactory.createClient(pinnedSha256Hex = expectedFp)
            val url = server.url("/radio/v1/info")
            pinnedOkClient.newCall(Request.Builder().url(url).get().build()).execute().use { resp ->
                assertEquals(200, resp.code)
                assertEquals("""{"ok":true}""", resp.body?.string())
            }

            // 2. Wrong fingerprint must fail TLS verification
            server.enqueue(MockResponse().setResponseCode(200).setBody("""{"ok":true}"""))
            val wrongFp = "f".repeat(64).let { if (it == expectedFp) "0".repeat(64) else it }
            val wrongPinClient = PinningOkHttpFactory.createClient(pinnedSha256Hex = wrongFp)
            try {
                wrongPinClient.newCall(Request.Builder().url(url).get().build()).execute().close()
                fail("Expected SSLException when TLS certificate fingerprint mismatches")
            } catch (e: SSLException) {
                assertTrue(e.message != null || e.cause != null)
            }

            // 3. Default unpinned client must reject unknown self-signed CA
            server.enqueue(MockResponse().setResponseCode(200).setBody("""{"ok":true}"""))
            val defaultClient = PinningOkHttpFactory.createClient(pinnedSha256Hex = "")
            try {
                defaultClient.newCall(Request.Builder().url(url).get().build()).execute().close()
                fail("Expected SSLException for untrusted self-signed cert without pin")
            } catch (_: SSLException) {
                // Expected
            }
        } finally {
            server.shutdown()
            fixture.tempDir.deleteRecursively()
        }
    }
}
