package com.example.navbridge

import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import java.util.concurrent.Executors

/**
 * Media handling that runs when MainActivity is not alive (Home/Connect or
 * backgrounded). It keeps the device media screen useful by sending the same
 * basic state plus album art and synchronized lyric windows.
 */
object MediaBridge {
    @Volatile var mainActive: Boolean = false
    private var lastTitle: String? = null
    private var lastArtist: String? = null
    private var lastAlbum: String? = null
    private var lastTrackId: String = ""
    private var lastArtId: String = ""
    private var lastLyricKey: String = ""
    private var lastLyricWindow: String = ""
    private var lyricCleared = true
    private var lyricSource = "NONE"
    private var lyricMode = 0
    private var lyricOffsetMs = 0
    @Volatile private var lyricLines: List<LyricsRepository.Line> = emptyList()
    private val lyricWorker = Executors.newSingleThreadExecutor()

    fun setUiActive(active: Boolean) {
        mainActive = active
    }

    fun handleLine(context: Context, line: String) {
        if (mainActive || !line.startsWith("M,")) return
        val cmd = line.removePrefix("M,").trim()
        if (cmd.startsWith("VOLSTEP,")) {
            cmd.substringAfter(',').toIntOrNull()?.let { MediaControl.volumeStep(context, it) }
            return
        }
        if (cmd == "LYRICSRC") {
            lyricMode = (lyricMode + 1) % 5
            reloadLyrics(context)
            return
        }
        if (cmd.startsWith("LYRSET,")) {
            lyricMode = cmd.substringAfter(',').toIntOrNull()?.coerceIn(0, 4) ?: 0
            reloadLyrics(context)
            return
        }
        if (cmd.startsWith("LYROFFSET,")) {
            lyricOffsetMs = cmd.substringAfter(',').toIntOrNull()?.coerceIn(-2000, 2000) ?: 0
            lastLyricWindow = ""
            return
        }
        when (cmd) {
            "TOGGLE" -> MediaControl.toggle(context)
            "NEXT" -> MediaControl.next(context)
            "PREV" -> MediaControl.prev(context)
            "VOLUP" -> MediaControl.volumeUp(context)
            "VOLDOWN" -> MediaControl.volumeDown(context)
        }
    }

    fun sendState(context: Context) {
        if (mainActive || !BleSession.verified) return
        val playing = MediaControl.isPlaying(context) ?: false
        BleSession.send("M,STATE,${if (playing) 1 else 0}")
        MediaControl.progress(context)?.let {
            BleSession.send("M,POS,${it.positionMs},${it.durationMs}")
        }
        MediaControl.volume(context)?.let {
            BleSession.send("M,VOL,${it.first},${it.second}")
        }

        val meta = MediaControl.metadata(context)
        if (meta == null) {
            if (lastTitle != null || lastArtist != null || lastAlbum != null) {
                lastTitle = null
                lastArtist = null
                lastAlbum = null
                lastTrackId = ""
                lastArtId = ""
                lastLyricKey = ""
                lyricLines = emptyList()
                lyricSource = "NONE"
                if (!lyricCleared) {
                    BleSession.send("M,LYRIC,CLR")
                    lyricCleared = true
                }
                BleSession.send("M,TITLE,")
                BleSession.send("M,ARTIST,")
                BleSession.send("M,ALBUM,")
                BleSession.send("M,ART,0")
            }
            return
        }

        val title = meta.title.trim()
        val artist = meta.artist.trim()
        val album = meta.album.trim()
        val trackId = "$artist\u0001$album\u0001${meta.durationMs}"
        val changed = trackId != lastTrackId
        if (title != lastTitle) {
            lastTitle = title
            BleSession.send("M,TITLE,${Uri.encode(clip(title, 96))}")
        }
        if (artist != lastArtist) {
            lastArtist = artist
            BleSession.send("M,ARTIST,${Uri.encode(clip(artist, 64))}")
        }
        if (album != lastAlbum) {
            lastAlbum = album
            BleSession.send("M,ALBUM,${Uri.encode(clip(album, 64))}")
        }
        if (changed) {
            lastTrackId = trackId
            lastArtId = ""
            lastLyricKey = ""
            lastLyricWindow = ""
            lyricLines = emptyList()
            lyricSource = "WAIT"
            if (!lyricCleared) {
                BleSession.send("M,LYRIC,CLR")
                lyricCleared = true
            }
            loadLyrics(context, meta.copy(title = title))
            sendArt(context, meta, trackId)
        } else {
            sendArt(context, meta, trackId)
        }
        sendLyricWindow(context)
    }

    private fun sendArt(context: Context, meta: MediaControl.Meta, trackId: String) {
        if (trackId == lastArtId) return
        val bitmap = MediaControl.albumArt(context) ?: return
        val w = 96
        val h = 96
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
        if (BleSession.sendBulk(BleClient.TYPE_ALBUM, 1, out)) lastArtId = trackId
    }

    private fun loadLyrics(context: Context, meta: MediaControl.Meta) {
        val key = "${meta.title}|${meta.artist}|${meta.album}|$lyricMode"
        if (key == lastLyricKey) return
        lastLyricKey = key
        lyricLines = emptyList()
        lyricSource = "WAIT"
        lastLyricWindow = ""
        if (!lyricCleared) {
            BleSession.send("M,LYRIC,CLR")
            lyricCleared = true
        }
        lyricWorker.execute {
            val result = runCatching {
                LyricsRepository.fetch(meta.title, meta.artist, meta.album, meta.durationMs, lyricMode)
            }.getOrDefault(LyricsRepository.Result(emptyList(), "NONE"))
            if (key != lastLyricKey) return@execute
            lyricLines = result.lines
            lyricSource = result.source
            if (BleSession.verified) {
                BleSession.send("M,LYRICSRC,$lyricSource")
            }
            lastLyricWindow = ""
        }
    }

    private fun reloadLyrics(context: Context) {
        val meta = MediaControl.metadata(context) ?: return
        lastLyricKey = ""
        loadLyrics(context, meta)
    }

    private fun sendLyricWindow(context: Context) {
        if (lyricLines.isEmpty()) return
        val pos = MediaControl.progress(context)?.positionMs ?: 0L
        val effective = if (lyricSource == "NE") (pos - lyricOffsetMs).coerceAtLeast(0) else pos
        var active = 0
        for (i in lyricLines.indices) {
            if (lyricLines[i].timeMs <= effective) active = i else break
        }
        var start = (active - 2).coerceAtLeast(0)
        if (start + 5 > lyricLines.size) start = (lyricLines.size - 5).coerceAtLeast(0)
        val window = ArrayList<String>(5)
        for (i in 0 until 5) {
            val idx = start + i
            window.add(if (idx in lyricLines.indices) lyricLines[idx].text else "")
        }
        val key = "$start|$active|${window.joinToString("\u0001")}"
        if (key == lastLyricWindow) return
        lastLyricWindow = key
        BleSession.send("M,LYRIC,CLR")
        for (i in 0 until 5) {
            BleSession.send("M,LYRIC,$i,${Uri.encode(clip(window[i], 120))}")
        }
        BleSession.send("M,LYRICPOS,${active - start}")
        lyricCleared = false
    }

    private fun clip(value: String, max: Int): String =
        if (value.length <= max) value else value.substring(0, max)
}
