package com.xcmusic.companion.data

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test

class PairingUriParserTest {

    @Test
    fun parseHttpsPinnedPairingUri() {
        val fp = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        val uri = "xcmusic-radio://pair?url=https%3A%2F%2F192.168.1.42%3A8443%2F&code=ab12cd34&fp=${fp.uppercase()}"
        val parsed = PairingUriParser.parse(uri)
        assertNotNull(parsed)
        assertEquals("https://192.168.1.42:8443", parsed!!.baseUrl)
        assertEquals("AB12-CD34", parsed.code)
        assertEquals(fp, parsed.certFingerprint)
    }

    @Test
    fun parsePlainHttpPairingUriWithoutPin() {
        val uri = "xcmusic-radio://pair?url=http%3A%2F%2F10.0.2.2%3A8090&code=WXYZ-9876"
        val parsed = PairingUriParser.parse(uri)
        assertNotNull(parsed)
        assertEquals("http://10.0.2.2:8090", parsed!!.baseUrl)
        assertEquals("WXYZ-9876", parsed.code)
        assertEquals("", parsed.certFingerprint)
    }

    @Test
    fun rejectsInvalidSchemeOrMissingCode() {
        assertNull(PairingUriParser.parse("https://example.com/pair?url=http://1.2.3.4:8090&code=ABCD-1234"))
        assertNull(PairingUriParser.parse("xcmusic-radio://pair?url=http%3A%2F%2F1.2.3.4%3A8090"))
        assertNull(PairingUriParser.parse("xcmusic-radio://pair?url=http%3A%2F%2F1.2.3.4%3A8090&code=123"))
        assertNull(PairingUriParser.parse("xcmusic-radio://pair?code=ABCD-1234"))
    }

    @Test
    fun normalizeBaseUrlHandlesBareHostAndTrailingSlashes() {
        assertEquals("http://192.168.0.5:8090", PairingUriParser.normalizeBaseUrl("192.168.0.5:8090///"))
        assertEquals("https://radio.example.com/live", PairingUriParser.normalizeBaseUrl("https://radio.example.com/live/"))
        assertEquals("", PairingUriParser.normalizeBaseUrl("ftp://invalid.example.com"))
    }

    @Test
    fun normalizeFingerprintAcceptsColonSeparatedAndRejectsWrongLength() {
        val raw = "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:" +
            "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99"
        val expected = "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899"
        assertEquals(expected, PairingUriParser.normalizeFingerprint(raw))
        assertEquals("", PairingUriParser.normalizeFingerprint("deadbeef"))
    }

    @Test
    fun parseTrackPreservesUnsigned64BitTrackId() {
        val hugeId = "18446744073709551615"
        val obj = JSONObject()
            .put("track_id", hugeId)
            .put("title", "Hyperion")
            .put("artist", "Synthwave Lab")
            .put("bpm", 128.5)
            .put("has_mir", true)
            .put("can_download", true)

        val track = RadioJsonParsers.parseTrack(obj)
        assertEquals(hugeId, track.trackId)
        assertEquals("Hyperion", track.title)
        assertEquals("Synthwave Lab", track.artist)
        assertEquals(128.5, track.bpm, 0.001)
        assertEquals(true, track.hasMir)
        assertEquals(true, track.canDownload)
    }

    @Test
    fun formatDurationFormatsMinutesAndHours() {
        assertEquals("00:00", RadioJsonParsers.formatDuration(-5.0))
        assertEquals("01:05", RadioJsonParsers.formatDuration(65.0))
        assertEquals("1:01:01", RadioJsonParsers.formatDuration(3661.0))
    }
}
