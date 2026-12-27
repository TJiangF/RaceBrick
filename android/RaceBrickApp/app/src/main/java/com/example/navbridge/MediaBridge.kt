package com.example.navbridge

import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.util.concurrent.Executors

/**
 * Process-level media sync coordinator. It owns the complete media pump
 * (state/progress/volume/metadata/album cover/lyrics/ACK/watchdog) so track
 * changes and album art keep updating while MainActivity is in the background.
 *
 * Driven by [MediaKeepAliveService] (500 ms tick) and fed BLE lines by
 * [BleSession]. Activities only forward UI actions and display logs, so there
 * is a single pump owner and no duplicate sends.
 */
object MediaBridge {
    interface UiListener {
        fun onLog(message: String)
        fun onStatus(message: String)
    }

    private val main = Handler(Looper.getMainLooper())
    private val lyricWorker = Executors.newSingleThreadExecutor()
    private val uiListeners = LinkedHashSet<UiListener>()
    private var appContext: Context? = null
    private var prefsLoaded = false

    /** Only used to decide whether a notification-access Settings prompt may
     *  be opened; the media pump never depends on UI visibility. */
    @Volatile var uiVisible: Boolean = false

    private var lastMediaState: Boolean? = null
    private var lastMediaMeta: String? = null
    private var mediaIdentity: String = ""
    private var stableTitle: String = ""
    private var lastRawTitle: String = ""
    private var lastMediaPositionMs: Long = -1L
    private var lastAlbumKey: String? = null
    private var lastArtIdentity: String = ""
    private var lastArtSentIdentity: String = ""
    private var lastArtSrcSig: String = ""
    private var lastArtSkipSig: String = ""
    private var artTxSeq: Int = 0
    private var artHoldUntil: Long = 0L
    private var artAckSeen: Boolean = true
    private var artAckToken: Int = 0
    private var artRetryCount: Int = 0
    private var artWatchdog: Runnable? = null
    private var lastNotifLyric: String = ""
    private var coverRefreshToken: Int = 0
    private var coverRefreshAttempts: Int = 0
    private var coverRefreshPendingToken: Int = -1
    private var albumBulkId: Int = 0

    // System/player title channel is the default lyric source. Set this to
    // true only when you deliberately want LRCLIB/NetEase network lookup.
    private val onlineLyricsEnabled = true
    private var lyricLines: List<LyricsRepository.Line> = emptyList()
    private var systemLyric: String = ""
    private var systemLyricSent: String = ""
    private var lyricKey: String = ""
    private var lyricMode: Int = 0
    private var lyricOffsetMs: Int = 0
    private var forceFirstLyric: Boolean = false
    private var preferNotificationLyric: Boolean = false
    private val lyricModeNames = arrayOf("AUTO", "LRCLIB", "NETEASE", "NOTIF", "TITLE")
    private var lyricSource: String = "NONE"
    private var lastLyricSourceSent: String = ""
    private var lyricWindowKey: String = ""
    private var lyricCleared = true
    private val lyricCache = HashMap<String, LyricsRepository.Result>()
    private var mediaPrompted = false

    private val coverRefreshTimeout = Runnable {
        val token = coverRefreshPendingToken
        if (token < 0) return@Runnable
        val ctx = appContext ?: return@Runnable
        if (coverRefreshAttempts < 5) {
            log("封面刷新超时，重试")
            startCoverRefreshAttempt(ctx)
        } else {
            coverRefreshPendingToken = -1
            log("封面刷新失败：设备未确认")
        }
    }

    private val readyRetry = Runnable {
        val ctx = appContext ?: return@Runnable
        if (BleSession.verified && stableTitle.isBlank()) {
            mediaIdentity = ""
            sendMediaMetadata(ctx)
            sendLyricWindow(ctx)
        }
    }

    private val readyCoverRefresh = Runnable {
        val ctx = appContext ?: return@Runnable
        if (BleSession.verified) forceCoverRefresh(ctx)
    }

    fun ensureContext(context: Context) {
        val app = context.applicationContext
        if (appContext == null) appContext = app
        if (!prefsLoaded) {
            prefsLoaded = true
            lyricOffsetMs = app.getSharedPreferences("navbridge", Context.MODE_PRIVATE)
                .getInt("lyric_offset2", 0).coerceIn(-2000, 2000)
        }
    }

    fun addUiListener(listener: UiListener) {
        uiListeners += listener
    }

    fun removeUiListener(listener: UiListener) {
        uiListeners -= listener
    }

    fun updateUiVisible(visible: Boolean) {
        uiVisible = visible
    }

    private fun log(msg: String) {
        uiListeners.toList().forEach { it.onLog(msg) }
    }

    private fun status(msg: String) {
        uiListeners.toList().forEach { it.onStatus(msg) }
    }

    /** BLE lines consumed by the process-level media coordinator. */
    fun handlesLine(line: String): Boolean =
        line == "#R,ART,OK" || line.startsWith("#R,COVER,") || line.startsWith("M,")

    /** Handle a BLE notification line. Must run on the main thread. */
    fun handleLine(context: Context, line: String) {
        ensureContext(context)
        when {
            line == "#R,ART,OK" -> handleArtAck()
            line.startsWith("#R,COVER,") -> handleCoverRefreshAck(line)
            line.startsWith("M,") -> handleMediaCommand(context, line.removePrefix("M,").trim())
        }
    }

    /** Called by the keep-alive service every 500 ms. */
    fun tick(context: Context) {
        ensureContext(context)
        if (!BleSession.initialized || !BleSession.verified) return
        sendMediaState(context)
        sendMediaProgress(context)
        sendMediaVolume(context)
        sendMediaMetadata(context)
        sendLyricWindow(context)
    }

    /** Reset per-connection media state after the device handshake completes. */
    fun onBleReady(context: Context) {
        ensureContext(context)
        main.removeCallbacks(readyRetry)
        main.removeCallbacks(readyCoverRefresh)
        main.removeCallbacks(coverRefreshTimeout)
        lastMediaState = null
        lastMediaMeta = null
        mediaIdentity = ""
        stableTitle = ""
        lastRawTitle = ""
        lastMediaPositionMs = -1L
        lastAlbumKey = null
        lastArtIdentity = ""
        lastArtSentIdentity = ""
        lastArtSrcSig = ""
        lastArtSkipSig = ""
        artHoldUntil = 0L
        cancelArtWatchdog()
        coverRefreshPendingToken = -1
        coverRefreshAttempts = 0
        lyricKey = ""
        lyricSource = "NONE"
        lastLyricSourceSent = ""
        lyricLines = emptyList()
        systemLyric = ""
        systemLyricSent = ""
        lyricWindowKey = ""
        lyricCleared = true
        forceFirstLyric = false
        preferNotificationLyric = false
        lastNotifLyric = ""
        BleSession.send("M,LYRMODE,$lyricMode")
        BleSession.send("M,LYROFF,$lyricOffsetMs")
        sendMediaState(context)
        sendMediaProgress(context)
        sendMediaVolume(context)
        sendMediaMetadata(context)
        sendLyricWindow(context)
        // If the player had not published its MediaSession yet at the instant
        // BLE verified, retry once after it settles.
        main.postDelayed(readyRetry, 1200)
        main.postDelayed(readyCoverRefresh, 900)
    }

    /** Cancel retries/watchdogs when BLE drops or is disconnected. */
    fun onDisconnected() {
        main.removeCallbacks(readyRetry)
        main.removeCallbacks(readyCoverRefresh)
        main.removeCallbacks(coverRefreshTimeout)
        cancelArtWatchdog()
        coverRefreshPendingToken = -1
    }

    private fun forceCoverRefresh(context: Context) {
        if (!BleSession.verified) return
        coverRefreshAttempts = 0
        startCoverRefreshAttempt(context)
    }

    private fun startCoverRefreshAttempt(context: Context) {
        if (!BleSession.verified) return
        coverRefreshAttempts++
        val token = ++coverRefreshToken
        coverRefreshPendingToken = token
        log("封面刷新请求 #$coverRefreshAttempts token=$token")
        BleSession.send("#CR,$token")
        // Force the normal metadata path to resend the current bitmap.
        lastArtSentIdentity = ""
        artHoldUntil = 0L
        sendMediaMetadata(context)
        main.removeCallbacks(coverRefreshTimeout)
        main.postDelayed(coverRefreshTimeout, 2000)
    }

    private fun cancelArtWatchdog() {
        artWatchdog?.let { main.removeCallbacks(it) }
        artWatchdog = null
        artAckSeen = true
        artAckToken++
        artRetryCount = 0
    }

    private fun armArtWatchdog() {
        artAckSeen = false
        artAckToken++
        val token = artAckToken
        artWatchdog?.let { main.removeCallbacks(it) }
        val r = Runnable {
            if (artAckSeen || token != artAckToken || !BleSession.verified) return@Runnable
            if (artRetryCount >= 3) {
                log("封面确认超时：停止重试")
                return@Runnable
            }
            artRetryCount++
            log("封面5秒未确认，重发 #$artRetryCount")
            lastArtSentIdentity = ""
            artHoldUntil = 0L
            appContext?.let { sendMediaMetadata(it) }
        }
        artWatchdog = r
        main.postDelayed(r, 5000)
    }

    private fun handleArtAck() {
        artAckSeen = true
        artRetryCount = 0
        artWatchdog?.let { main.removeCallbacks(it) }
        artWatchdog = null
        coverRefreshPendingToken = -1
        main.removeCallbacks(coverRefreshTimeout)
    }

    private fun handleCoverRefreshAck(line: String) {
        val p = line.split(',')
        if (p.size < 4 || p[0] != "#R" || p[1] != "COVER") return
        val token = p[2].toIntOrNull() ?: return
        if (token != coverRefreshPendingToken) return
        coverRefreshPendingToken = -1
        main.removeCallbacks(coverRefreshTimeout)
        log("封面刷新完成：设备已确认 token=$token")
    }

    private fun sendMediaProgress(context: Context) {
        if (!BleSession.initialized || !BleSession.verified) return
        val p = MediaControl.progress(context) ?: return
        BleSession.send("M,POS,${p.positionMs},${p.durationMs}")
    }

    private fun sendMediaState(context: Context) {
        if (!BleSession.initialized || !BleSession.verified) return
        // Send a heartbeat even when unchanged. If the phone pauses while an
        // older device still shows PLAYING, the next second corrects it.
        val playing = MediaControl.isPlaying(context) ?: false
        lastMediaState = playing
        BleSession.send("M,STATE,${if (playing) 1 else 0}")
    }

    private fun normalizeMediaMeta(m: MediaControl.Meta): MediaControl.Meta {
        var title = m.title.trim()
        var artist = m.artist.trim()
        // Some players expose artist as "Title - Artist" (and sometimes repeat
        // the title), which breaks both the display and lyrics lookup.
        if (title.isNotEmpty() && artist.startsWith(title)) {
            artist = artist.substring(title.length).trim()
                .trimStart('-', '–', '—', ':', '：').trim()
            if (artist.contains(" - ")) artist = artist.substringAfterLast(" - ").trim()
        }
        if (artist.isNotEmpty() && title.endsWith(" - $artist")) {
            title = title.removeSuffix(" - $artist").trim()
        }
        return m.copy(title = title, artist = artist)
    }

    private fun sendMediaMetadata(context: Context) {
        if (!BleSession.initialized || !BleSession.verified) return
        val raw = MediaControl.metadata(context)
        val m = raw?.let { normalizeMediaMeta(it) }
        if (m == null) {
            if (lastMediaMeta != "") {
                lastMediaMeta = ""
                mediaIdentity = ""
                stableTitle = ""
                systemLyric = ""
                systemLyricSent = ""
                BleSession.send("M,TITLE,")
                BleSession.send("M,ARTIST,")
                BleSession.send("M,ALBUM,")
                clearAlbumArt()
                lastAlbumKey = null
                lastArtIdentity = ""
                lastArtSentIdentity = ""
                lastArtSrcSig = ""
                lastArtSkipSig = ""
                cancelArtWatchdog()
                loadLyrics(context, null)
            }
            return
        }
        val progress = MediaControl.progress(context)
        val duration = if (m.durationMs > 0) m.durationMs
                       else progress?.durationMs ?: 0L
        val pos = progress?.positionMs ?: 0L
        // Identity normally changes on a track change. If a player omits
        // artist/album/duration, a position reset is the reliable fallback.
        val positionReset = lastMediaPositionMs > 8000L && pos < 4000L
        // Do not use the title as a lyric update trigger. Some music apps put
        // the current lyric line into the title field; identity uses the
        // stable artist/album/duration tuple instead.
        // Duration disambiguates different tracks by the same artist/album.
        // The raw title can be replaced by a lyric line by some players, so it
        // is not used as the primary track identity here.
        val identity = "${m.artist}\u0001${m.album}\u0001${m.durationMs}"
        val trackChanged = identity != mediaIdentity ||
            (positionReset && m.title.isNotBlank() && m.title != stableTitle)
        if (trackChanged) {
            // A manually selected lyric source is only for the current song.
            // Every new track returns to the automatic matching rules.
            if (lyricMode != 0) {
                lyricMode = 0
                preferNotificationLyric = false
                BleSession.send("M,LYRMODE,0")
                log("歌词模式恢复：AUTO")
            }
            mediaIdentity = identity
            stableTitle = m.title
            lastRawTitle = m.title
            lastMediaMeta = identity
            systemLyric = ""
            systemLyricSent = ""
            forceFirstLyric = false
            lastNotifLyric = MediaNotificationArt.lyric
            preferNotificationLyric = false
            cancelArtWatchdog()
            artHoldUntil = SystemClock.elapsedRealtime() + 450L
            log("曲目变化：$stableTitle / ${m.artist} / ${m.album}")
            val title = stableTitle.ifBlank { m.artist }
            BleSession.send("M,TITLE,${Uri.encode(clipUtf8(title, 96))}")
            BleSession.send("M,ARTIST,${Uri.encode(clipUtf8(m.artist, 64))}")
            BleSession.send("M,ALBUM,${Uri.encode(clipUtf8(m.album, 64))}")
            loadLyrics(context, m.copy(title = stableTitle))
        } else if (m.title != lastRawTitle) {
            // Some players write the current lyric line into the title/display
            // title. Keep the first title as the song name and use later title
            // changes as a lyric fallback when no LRC is available.
            lastRawTitle = m.title
            if ((lyricMode == 0 || lyricMode == 4) &&
                lyricLines.isEmpty() && m.title.isNotBlank() && m.title != stableTitle) {
                systemLyric = m.title
                lyricSource = "TITL"
                sendLyricSource(context, true)
                log("歌词回退：标题通道")
            }
        }
        val notifLine = MediaNotificationArt.lyric.trim()
        if (notifLine.isNotEmpty() && notifLine != lastNotifLyric) {
            lastNotifLyric = notifLine
            log("通知歌词候选：$notifLine")
            val cjkTrack = containsCjk(m.title + m.artist + m.album)
            val autoNe = lyricMode == 0 && isAllChineseTitle(m.title)
            val validLine = notifLine.length > 1 &&
                !notifLine.equals(m.title, true) &&
                !notifLine.equals(m.artist, true) &&
                !notifLine.equals(m.album, true)
            // For fully-Chinese titles AUTO selects NETEASE directly. Other
            // Chinese-content tracks may use the status-bar notification line.
            if (validLine && ((lyricMode == 0 && cjkTrack && !autoNe) ||
                              ((lyricMode == 3 || (lyricMode == 0 && !autoNe)) && lyricLines.isEmpty()))) {
                systemLyric = notifLine
                lyricSource = "NOTI"
                if (lyricMode == 0 && cjkTrack) {
                    preferNotificationLyric = true
                    log("歌词优先级：中文通知歌词")
                }
                sendLyricSource(context, true)
            }
        }
        sendLyricSource(context)
        lastMediaPositionMs = pos
        val art = MediaControl.albumArt(context)
        val artSig = if (art == null) "null"
                     else "${art.width}x${art.height}#${bitmapSampleHash(art)}"
        if (artSig != lastArtSrcSig) {
            lastArtSrcSig = artSig
            log("封面源：$artSig")
        }
        val trackArtIdentity = "$mediaIdentity|$stableTitle"
        if (trackChanged) {
            // Old notification/metadata can survive a skip for a moment.
            // Clear the old cover immediately (and drop queued old cover
            // chunks) then give the player a short settle window before
            // latching the new bitmap.
            lastArtIdentity = trackArtIdentity
            lastArtSentIdentity = ""
            lastArtSkipSig = ""
            clearAlbumArt()
            log("封面清除：切歌")
        }
        val nowMs = SystemClock.elapsedRealtime()
        if (art != null) {
            // Some players expose the cover through two sources (metadata and
            // the MediaStyle notification) that can alternate with slightly
            // different bytes. Send at most one cover per track so the device
            // does not blink between variants. A reconnect resets this below.
            if (nowMs >= artHoldUntil && trackArtIdentity != lastArtSentIdentity) {
                if (sendAlbumArt(context, art)) {
                    lastAlbumKey = "${art.width}x${art.height}:$trackArtIdentity"
                    lastArtIdentity = trackArtIdentity
                    lastArtSentIdentity = trackArtIdentity
                    artTxSeq++
                    log("封面发送 #$artTxSeq：$artSig")
                } else {
                    log("封面发送失败：等待 MTU/连接，稍后重试")
                }
            } else if (nowMs >= artHoldUntil && artSig != lastArtSkipSig) {
                lastArtSkipSig = artSig
                log("封面保持：同曲已有封面，跳过 $artSig")
            }
        } else if (trackArtIdentity != lastArtIdentity) {
            // Only clear when the track changed. A transient null from the
            // MediaSession must not erase a cover that was already shown.
            lastArtIdentity = trackArtIdentity
            lastAlbumKey = "none"
            log("封面清除：当前曲目没有封面")
            clearAlbumArt()
        }
    }

    private fun clearAlbumArt() {
        // Drop not-yet-sent old cover chunks first so they cannot arrive after
        // the clear/new cover; control lines and type 5 frames stay queued.
        BleSession.clearAlbumBulk()
        BleSession.send("M,ART,0")
    }

    private fun loadLyrics(context: Context, m: MediaControl.Meta?) {
        val key = if (m == null) "" else "${m.title}|${m.artist}|${m.album}"
        if (key == lyricKey) return
        lyricKey = key
        lyricLines = emptyList()
        lyricSource = "WAIT"
        lyricWindowKey = ""
        if (!lyricCleared) { BleSession.send("M,LYRIC,CLR"); lyricCleared = true }
        if (m == null || m.title.isBlank()) {
            lyricSource = "NONE"
            sendLyricSource(context)
            return
        }
        if (!onlineLyricsEnabled) {
            lyricSource = "OFF"
            log("歌词：系统标题通道（不联网）")
            return
        }
        val cached = lyricCache[key]
        if (cached != null) {
            lyricLines = cached.lines
            lyricSource = cached.source
            if (cached.lines.isNotEmpty()) forceFirstLyric = true
            return
        }
        val effectiveMode = effectiveLyricMode(m.title)
        if (effectiveMode == 3) {
            lyricSource = "NOTI"
            lastNotifLyric = ""
            sendLyricSource(context, true)
            return
        }
        if (effectiveMode == 4) {
            lyricSource = "TITL"
            lastRawTitle = stableTitle
            sendLyricSource(context, true)
            return
        }
        val title = m.title
        val artist = m.artist
        val album = m.album
        val duration = if (m.durationMs > 0) m.durationMs
                       else MediaControl.progress(context)?.durationMs ?: 0L
        log("歌词请求：$title / $artist")
        lyricWorker.execute {
            val result = LyricsRepository.fetch(title, artist, album, duration, effectiveMode)
            main.post {
                val ctx = appContext ?: return@post
                if (lyricKey == key) {
                    lyricCache[key] = result
                    lyricLines = result.lines
                    lyricWindowKey = ""
                    if (result.lines.isNotEmpty()) {
                        forceFirstLyric = true
                        if (preferNotificationLyric && systemLyric.isNotEmpty()) {
                            // Keep the NotificationListenerService line as the
                            // priority source for Chinese tracks; network LRC
                            // remains available as fallback data.
                            lyricSource = "NOTI"
                        } else {
                            systemLyric = ""
                            systemLyricSent = ""
                            lyricSource = result.source
                        }
                    } else if (systemLyric.isEmpty()) {
                        lyricSource = "NONE"
                    }
                    sendLyricSource(ctx, true)
                    if (result.lines.isNotEmpty()) {
                        log("歌词首句：${result.lines.first().text}")
                    }
                    log(if (result.lines.isEmpty()) "歌词：LRCLIB/网易云均未找到 / ${result.source}" else "歌词：${result.lines.size} 行 / ${result.source}")
                }
            }
        }
    }

    private fun setLyricOffset(context: Context, ms: Int) {
        lyricOffsetMs = ms.coerceIn(-2000, 2000)
        context.getSharedPreferences("navbridge", Context.MODE_PRIVATE).edit()
            .putInt("lyric_offset2", lyricOffsetMs).apply()
        lyricWindowKey = ""
        BleSession.send("M,LYROFF,$lyricOffsetMs")
        log("歌词偏移：${lyricOffsetMs}ms")
        sendLyricWindow(context)
    }

    private fun setLyricMode(context: Context, index: Int) {
        lyricMode = index.coerceIn(0, lyricModeNames.size - 1)
        lyricCache.clear()
        lyricKey = ""
        lyricLines = emptyList()
        lyricWindowKey = ""
        systemLyric = ""
        systemLyricSent = ""
        lastNotifLyric = ""
        lastRawTitle = stableTitle
        preferNotificationLyric = false
        lyricSource = "WAIT"
        if (!lyricCleared) { BleSession.send("M,LYRIC,CLR"); lyricCleared = true }
        BleSession.send("M,LYRMODE,$lyricMode")
        sendLyricSource(context, true)
        log("歌词模式：${lyricModeNames[lyricMode]}")
        val raw = MediaControl.metadata(context)
        val m = raw?.let { normalizeMediaMeta(it) }
        if (m == null) {
            lyricSource = "NONE"
            sendLyricSource(context, true)
            return
        }
        loadLyrics(context, m.copy(title = stableTitle.ifBlank { m.title }))
        sendLyricWindow(context)
    }

    private fun cycleLyricMode(context: Context) {
        setLyricMode(context, (lyricMode + 1) % lyricModeNames.size)
    }

    private fun clipUtf8(s: String, maxBytes: Int): String {
        if (s.toByteArray(Charsets.UTF_8).size <= maxBytes) return s
        val out = StringBuilder()
        var bytes = 0
        var i = 0
        while (i < s.length) {
            val cp = s.codePointAt(i)
            val n = when {
                cp < 0x80 -> 1
                cp < 0x800 -> 2
                cp < 0x10000 -> 3
                else -> 4
            }
            if (bytes + n > maxBytes) break
            out.appendCodePoint(cp)
            bytes += n
            i += Character.charCount(cp)
        }
        return out.toString()
    }

    private fun containsCjk(s: String): Boolean =
        s.any { it.code in 0x3400..0x9FFF }

    private fun isAllChineseTitle(title: String): Boolean {
        val t = title.trim()
        if (t.isEmpty()) return false
        val punct = "，。！？；：、（）【】《》“”‘’…—～·"
        return t.all { ch ->
            ch.code in 0x3400..0x9FFF || ch.isWhitespace() || punct.indexOf(ch) >= 0
        }
    }

    private fun effectiveLyricMode(title: String): Int =
        if (lyricMode == 0 && isAllChineseTitle(title)) 2 else lyricMode

    private fun sendLyricSource(context: Context, force: Boolean = false) {
        if (!BleSession.initialized || !BleSession.verified) return
        val code = lyricSource.ifBlank { "NONE" }
        if (force || code != lastLyricSourceSent) {
            lastLyricSourceSent = code
            BleSession.send("M,LYRICSRC,$code")
        }
    }

    private fun sendLyricWindow(context: Context) {
        if (!BleSession.initialized || !BleSession.verified) return
        sendLyricSource(context, true)
        if (preferNotificationLyric && systemLyric.isNotEmpty()) {
            if (systemLyric != systemLyricSent) {
                BleSession.send("M,LYRIC,CLR")
                BleSession.send("M,LYRIC,0,${Uri.encode(clipUtf8(systemLyric, 120))}")
                BleSession.send("M,LYRICPOS,0")
                systemLyricSent = systemLyric
                lyricCleared = false
            }
            return
        }
        if (lyricLines.isEmpty()) {
            if (systemLyric.isNotEmpty()) {
                if (systemLyric != systemLyricSent) {
                    BleSession.send("M,LYRIC,CLR")
                    BleSession.send("M,LYRIC,0,${Uri.encode(clipUtf8(systemLyric, 120))}")
                    BleSession.send("M,LYRICPOS,0")
                    systemLyricSent = systemLyric
                    lyricCleared = false
                }
                return
            }
            systemLyricSent = ""
            if (!lyricCleared) {
                BleSession.send("M,LYRIC,CLR")
                lyricCleared = true
            }
            return
        }
        val pos = MediaControl.progress(context)?.positionMs ?: 0L
        val effectivePos = if (lyricSource == "NE") (pos - lyricOffsetMs).coerceAtLeast(0) else pos
        var active = -1
        for (i in lyricLines.indices) {
            if (lyricLines[i].timeMs <= effectivePos) active = i else break
        }
        // Show the first available lyric during the intro instead of leaving
        // the screen blank until its timestamp. For NetEase the first real
        // lyric is the 5th raw LRC line because the first four are metadata.
        if (active < 0) active = 0
        // Guarantee the first available line is shown once when a fresh lyric
        // list arrives, even if network loading finished several seconds in.
        if (forceFirstLyric) {
            active = 0
            forceFirstLyric = false
            log("歌词定位：显示第一句")
        }
        var start = (active - 2).coerceAtLeast(0)
        if (start + 5 > lyricLines.size) start = (lyricLines.size - 5).coerceAtLeast(0)
        val window = ArrayList<String>(5)
        for (i in 0 until 5) {
            val idx = start + i
            window.add(if (idx in lyricLines.indices) lyricLines[idx].text else "")
        }
        val key = "$start|$active|${window.joinToString("\u0001")}"
        if (key == lyricWindowKey) return
        lyricWindowKey = key
        BleSession.send("M,LYRIC,CLR")
        for (i in 0 until 5) {
            BleSession.send("M,LYRIC,$i,${Uri.encode(clipUtf8(window[i], 120))}")
        }
        BleSession.send("M,LYRICPOS,${active - start}")
        lyricCleared = false
    }

    private fun bitmapSampleHash(bitmap: Bitmap): String {
        var h = 17L
        val stepX = (bitmap.width / 8).coerceAtLeast(1)
        val stepY = (bitmap.height / 8).coerceAtLeast(1)
        var y = 0
        while (y < bitmap.height) {
            var x = 0
            while (x < bitmap.width) {
                h = (h * 31 + bitmap.getPixel(x, y)) and 0xffffffffL
                x += stepX
            }
            y += stepY
        }
        return java.lang.Long.toHexString(h)
    }

    private fun sendAlbumArt(context: Context, bitmap: Bitmap): Boolean {
        if (!BleSession.initialized || !BleSession.verified) return false
        val w = AlbumArtSpec.SIZE
        val h = AlbumArtSpec.SIZE
        val scaled = Bitmap.createScaledBitmap(bitmap, w, h, true)
        val px = IntArray(w * h)
        scaled.getPixels(px, 0, w, 0, 0, w, h)
        val out = ByteArray(w * h * 2)
        for (i in px.indices) {
            val c = px[i]
            val r = (c shr 16) and 0xFF
            val g = (c shr 8) and 0xFF
            val b = c and 0xFF
            val v = ((r and 0xF8) shl 8) or ((g and 0xFC) shl 3) or (b shr 3)
            out[i * 2] = (v and 0xFF).toByte()
            out[i * 2 + 1] = ((v shr 8) and 0xFF).toByte()
        }
        if (scaled !== bitmap) scaled.recycle()
        var txHash = 2166136261L
        for (v in out) {
            txHash = (txHash xor (v.toLong() and 0xff)) * 16777619L
            txHash = txHash and 0xffffffffL
        }
        val id = MediaBulkId.next(albumBulkId)
        albumBulkId = id
        log("封面TX：${w}x${h} ${out.size}B hash=${java.lang.Long.toHexString(txHash)} id=$id")
        val ok = BleSession.sendAlbumBulk(id, out)
        if (ok) armArtWatchdog()
        return ok
    }

    /** Device media keys, volume steps and lyric settings (cmd without "M,"). */
    fun handleMediaCommand(context: Context, cmd: String) {
        ensureContext(context)
        if (cmd == "LYRICSRC") {
            cycleLyricMode(context)
            return
        }
        if (cmd.startsWith("VOLSTEP,")) {
            val delta = cmd.substringAfter(',').toIntOrNull()?.coerceIn(-50, 50) ?: return
            val ok = MediaControl.volumeStep(context, delta)
            log(if (ok) "媒体音量：${delta}%" else "媒体音量调整失败")
            status(if (ok) "音乐音量 $delta%" else "音量调整失败")
            main.postDelayed({
                appContext?.let { sendMediaVolume(it) }
            }, 200)
            return
        }
        if (cmd.startsWith("LYRSET,")) {
            cmd.substringAfter(',').toIntOrNull()?.let { setLyricMode(context, it) }
            return
        }
        if (cmd.startsWith("LYROFFSET,")) {
            cmd.substringAfter(',').toIntOrNull()?.let { setLyricOffset(context, it) }
            return
        }
        val ok = when (cmd) {
            "TOGGLE" -> MediaControl.toggle(context)
            "NEXT" -> MediaControl.next(context)
            "PREV" -> MediaControl.prev(context)
            "VOLUP" -> MediaControl.volumeUp(context)
            "VOLDOWN" -> MediaControl.volumeDown(context)
            else -> return
        }
        log(if (ok) "媒体控制：$cmd" else "媒体控制失败：$cmd")
        status(if (ok) "音乐：$cmd" else "音乐控制失败，请开启通知使用权")
        if (!MediaControl.hasAccess(context)) {
            log("请开启通知使用权，ESP 才能控制其他音乐 App")
            if (uiVisible && !mediaPrompted) {
                mediaPrompted = true
                MediaControl.openSettings(context)
            }
        }
        main.postDelayed({
            val ctx = appContext ?: return@postDelayed
            sendMediaState(ctx)
            sendMediaProgress(ctx)
            sendMediaVolume(ctx)
            sendMediaMetadata(ctx)
            sendLyricWindow(ctx)
        }, 450)
    }

    private fun sendMediaVolume(context: Context) {
        if (!BleSession.verified) return
        val v = MediaControl.volume(context) ?: return
        BleSession.send("M,VOL,${v.first},${v.second}")
    }
}
