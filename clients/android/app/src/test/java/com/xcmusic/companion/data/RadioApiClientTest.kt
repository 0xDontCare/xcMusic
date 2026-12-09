package com.xcmusic.companion.data

import kotlinx.coroutines.test.runTest
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Before
import org.junit.Test
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

class RadioApiClientTest {

    private lateinit var server: MockWebServer

    @Before
    fun setUp() {
        server = MockWebServer()
        server.start()
    }

    @After
    fun tearDown() {
        server.shutdown()
    }

    private fun baseUrl(): String = server.url("").toString().trimEnd('/')

    @Test
    fun infoAndPairEndpointsParsePayloadsAndSendHeaders() = runTest {
        server.enqueue(
            MockResponse().setBody(
                """
                {
                  "app": "xcMusic",
                  "version": "v1.2.1",
                  "api_version": "1.1",
                  "api_major": 1,
                  "api_minor": 1,
                  "station_name": "Studio Radio",
                  "broadcasting": true,
                  "public_stream": false,
                  "bitrate_kbps": 192,
                  "codec": "opus",
                  "listeners": 3,
                  "tls": false
                }
                """.trimIndent()
            )
        )
        server.enqueue(
            MockResponse().setBody(
                """
                {
                  "token": "tok_secret_123",
                  "session_id": 42,
                  "station_name": "Studio Radio",
                  "user": {
                    "user_id": 7,
                    "username": "dj_alice",
                    "can_control": true,
                    "can_download": true
                  }
                }
                """.trimIndent()
            )
        )

        val anonClient = RadioApiClient(baseUrl = baseUrl())
        val info = anonClient.getInfo()
        assertEquals("Studio Radio", info.stationName)
        assertEquals("1.1", info.apiVersion)
        assertEquals(1, info.apiMajor)
        assertEquals(1, info.apiMinor)
        assertTrue(info.broadcasting)
        assertEquals(192, info.bitrateKbps)
        assertEquals(3, info.listeners)

        val pairResp = anonClient.pair("ab12cd34", "Pixel 9")
        assertEquals("tok_secret_123", pairResp.token)
        assertEquals(42L, pairResp.sessionId)
        assertEquals("dj_alice", pairResp.user.username)
        assertTrue(pairResp.user.canControl)
        assertTrue(pairResp.user.canDownload)

        val infoReq = server.takeRequest()
        assertEquals("/radio/v1/info", infoReq.path)

        val pairReq = server.takeRequest()
        assertEquals("/radio/v1/auth/pair", pairReq.path)
        val pairJson = JSONObject(pairReq.body.readUtf8())
        assertEquals("AB12-CD34", pairJson.getString("code"))
        assertEquals("Pixel 9", pairJson.getString("device_name"))
    }

    @Test
    fun nowPlayingAndSearchEndpointsSupportQuerySyntaxAndUint64Ids() = runTest {
        val hugeTrackId = "18446744073709551600"
        server.enqueue(
            MockResponse().setBody(
                """
                {
                  "station_name": "Late Night FM",
                  "broadcasting": true,
                  "playback_status": "playing",
                  "elapsed_sec": 44.5,
                  "duration_sec": 210.0,
                  "shuffle": true,
                  "repeat_mode": "one",
                  "autodj_enabled": true,
                  "autodj_pool_ready": true,
                  "autodj_active_template": "T7 Vocal Mask",
                  "autodj_has_plan": true,
                  "autodj_transition_active": false,
                  "autodj_planned_template": "Phrase Blend + Bass Swap (T1)",
                  "autodj_out_cue_sec": 182.5,
                  "autodj_in_cue_sec": 14.0,
                  "autodj_overlap_bars": 8,
                  "autodj_next_track": {
                    "track_id": "990011",
                    "title": "Afterglow",
                    "artist": "Solaris",
                    "bpm": 124.0,
                    "key_label": "8A"
                  },
                  "music_square_enabled": true,
                  "music_square_valence": 0.72,
                  "music_square_arousal": 0.64,
                  "music_square_sharpness": 0.25,
                  "active_queue_pos": 2,
                  "queue_length": 12,
                  "track": {
                    "track_id": "$hugeTrackId",
                    "title": "Midnight Drive",
                    "artist": "Vector Echo",
                    "album": "Neon Grid",
                    "bpm": 124.0,
                    "key_label": "8A",
                    "has_mir": true,
                    "can_download": true
                  }
                }
                """.trimIndent()
            )
        )
        server.enqueue(
            MockResponse().setBody(
                """
                {
                  "total": 1,
                  "offset": 0,
                  "limit": 50,
                  "tracks": [
                    {
                      "track_id": "$hugeTrackId",
                      "title": "Midnight Drive",
                      "artist": "Vector Echo",
                      "album": "Neon Grid",
                      "duration_sec": 210.0,
                      "bpm": 124.0,
                      "has_mir": true,
                      "can_download": true
                    }
                  ]
                }
                """.trimIndent()
            )
        )

        val client = RadioApiClient(baseUrl = baseUrl(), token = "bearer_xyz")
        val np = client.getNowPlaying()
        assertEquals("playing", np.playbackStatus)
        assertTrue(np.autodjEnabled)
        assertTrue(np.autodjHasPlan)
        assertEquals("Phrase Blend + Bass Swap (T1)", np.autodjPlannedTemplate)
        assertEquals(182.5, np.autodjOutCueSec, 0.01)
        assertEquals(14.0, np.autodjInCueSec, 0.01)
        assertEquals(8, np.autodjOverlapBars)
        assertEquals("Afterglow", np.autodjNextTrack?.title)
        assertTrue(np.musicSquareEnabled)
        assertEquals(0.72f, np.musicSquareValence, 0.001f)
        assertEquals(hugeTrackId, np.track?.trackId)
        assertEquals("8A", np.track?.keyLabel)

        val page = client.getLibraryTracks(query = "?bpm>=120 artist:Vector", offset = 0, limit = 50)
        assertEquals(1, page.total)
        assertEquals(1, page.tracks.size)
        assertEquals(hugeTrackId, page.tracks.first().trackId)

        val npReq = server.takeRequest()
        assertEquals("Bearer bearer_xyz", npReq.getHeader("Authorization"))

        val searchReq = server.takeRequest()
        assertEquals("/radio/v1/library/tracks", searchReq.requestUrl?.encodedPath)
        assertEquals("?bpm>=120 artist:Vector", searchReq.requestUrl?.queryParameter("q"))
        assertEquals("50", searchReq.requestUrl?.queryParameter("limit"))
    }

    @Test
    fun controlEndpointsSendJsonAndPropagateForbiddenErrors() = runTest {
        server.enqueue(MockResponse().setBody("""{"ok":true}"""))
        server.enqueue(MockResponse().setBody("""{"ok":true}"""))
        server.enqueue(
            MockResponse()
                .setResponseCode(403)
                .setBody("""{"error":"forbidden","detail":"Control permission required"}""")
        )

        val client = RadioApiClient(baseUrl = baseUrl(), token = "tok_ctrl")
        client.controlPlayback("seek", positionSec = 91.5)
        client.controlMusicSquares(enabled = true, valence = 0.8f, arousal = 0.3f, sharpness = 0.4f)

        val seekReq = server.takeRequest()
        assertEquals("/radio/v1/control/playback", seekReq.path)
        val seekJson = JSONObject(seekReq.body.readUtf8())
        assertEquals("seek", seekJson.getString("action"))
        assertEquals(91.5, seekJson.getDouble("position_sec"), 0.001)

        val msReq = server.takeRequest()
        assertEquals("/radio/v1/control/music-squares", msReq.path)
        val msJson = JSONObject(msReq.body.readUtf8())
        assertTrue(msJson.getBoolean("enabled"))
        assertEquals(0.8, msJson.getDouble("valence"), 0.001)
        assertEquals(0.3, msJson.getDouble("arousal"), 0.001)
        assertEquals(0.4, msJson.getDouble("sharpness"), 0.001)

        try {
            client.controlQueueClear()
            fail("Expected RadioApiException on HTTP 403")
        } catch (e: RadioApiException) {
            assertEquals(403, e.statusCode)
            assertEquals("forbidden", e.errorCode)
            assertEquals("Control permission required", e.message)
        }
    }

    @Test
    fun bulkQueueControlsSendIndicesAndTrackIds() = runTest {
        server.enqueue(MockResponse().setBody("""{"ok":true}"""))
        server.enqueue(MockResponse().setBody("""{"ok":true}"""))
        server.enqueue(MockResponse().setBody("""{"ok":true}"""))

        val client = RadioApiClient(baseUrl = baseUrl(), token = "tok_bulk")
        client.controlQueuePlayTracks(listOf("100", "200"))
        client.controlQueueMoveIndices(listOf(1, 3), 0)
        client.controlQueueRemoveIndices(listOf(0, 2))

        val r1 = JSONObject(server.takeRequest().body.readUtf8())
        assertEquals("play_tracks", r1.getString("action"))
        assertEquals(2, r1.getJSONArray("track_ids").length())

        val r2 = JSONObject(server.takeRequest().body.readUtf8())
        assertEquals("move_indices", r2.getString("action"))
        assertEquals(0, r2.getInt("to"))
        assertEquals(2, r2.getJSONArray("indices").length())

        val r3 = JSONObject(server.takeRequest().body.readUtf8())
        assertEquals("remove_indices", r3.getString("action"))
        assertEquals(2, r3.getJSONArray("indices").length())
    }

    @Test
    fun downloadRequestContainsBearerTokenAndTrackId() {
        val client = RadioApiClient(baseUrl = baseUrl(), token = "dl_token")
        val req = client.buildDownloadRequest("9876543210987654321")
        assertEquals("Bearer dl_token", req.header("Authorization"))
        assertEquals("/radio/v1/tracks/9876543210987654321/download", req.url.encodedPath)
    }

    @Test
    fun sseStreamReceivesLiveStateEvent() {
        val ssePayload = buildString {
            append("event: state\n")
            append("""data: {"station_name":"SSE Live","broadcasting":true,"playback_status":"playing","listeners":5}""")
            append("\n\n")
        }
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "text/event-stream")
                .setBody(ssePayload)
        )

        val connectedLatch = CountDownLatch(1)
        val stateLatch = CountDownLatch(1)
        val receivedState = AtomicReference<NowPlayingState?>(null)

        val client = RadioApiClient(baseUrl = baseUrl(), token = "sse_tok")
        val source = client.openSseStream(
            onState = { st ->
                receivedState.set(st)
                stateLatch.countDown()
            },
            onConnected = { connectedLatch.countDown() },
            onError = { /* Stream closes normally after mock body ends */ }
        )
        try {
            assertTrue("SSE onConnected timed out", connectedLatch.await(5, TimeUnit.SECONDS))
            assertTrue("SSE state frame timed out", stateLatch.await(5, TimeUnit.SECONDS))
            val st = receivedState.get()
            assertNotNull(st)
            assertEquals("SSE Live", st!!.stationName)
            assertEquals("playing", st.playbackStatus)
            assertEquals(5, st.listeners)
        } finally {
            source.cancel()
        }
    }
}
