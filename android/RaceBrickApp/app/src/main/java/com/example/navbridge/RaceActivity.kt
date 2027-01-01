package com.example.navbridge

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.provider.Settings
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.InputFilter
import android.text.InputType
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.text.style.StyleSpan
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.CheckBox
import android.widget.HorizontalScrollView
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import java.util.zip.GZIPInputStream

class RaceActivity : LocalizedActivity() {
    companion object {
        const val EXTRA_AUTO_SYNC_UID = "auto_sync_uid"
        const val EXTRA_OFFLINE = "offline_cache"
        const val EXTRA_FORCE_LOCAL = "force_local"
        private const val REQUEST_SESSION_ANALYSIS = 2001
        private const val REQUEST_PUBLIC_TRACKS = 2002
        private const val REQUEST_CLOUD_LOGIN = 2003
    }

    private lateinit var tvStatus: TextView
    private lateinit var llList: LinearLayout
    private lateinit var pbLoad: ProgressBar
    private var busyDialog: AlertDialog? = null
    private var busyProgress: ProgressBar? = null
    private var busyText: TextView? = null

    private val main = Handler(Looper.getMainLooper())
    private val localDb by lazy { SyncLocalDb(this) }
    private var localMode = false
    private var offlineMode = false
    private var localUpdatedAt = 0L
    private val worker = Executors.newSingleThreadExecutor()
    private val satelliteWorker = Executors.newSingleThreadExecutor()
    private val cloudWorker = Executors.newSingleThreadExecutor()
    private val cloudApi = CloudApi()
    private var generation = 0

    private var tracks: List<RaceTrack> = emptyList()
    private var sessions: List<RaceSession> = emptyList()
    private var logs: List<RaceLogEntry> = emptyList()
    private var perfRecords: List<PerfRecord> = emptyList()
    private val traceCache = HashMap<Int, Map<Int, TraceData>>()
    private val sessionLapCache = HashMap<Int, List<LapDetail>>()
    private val logTraceCache = HashMap<Int, List<android.graphics.PointF>>()
    private val trackDetailCache = HashMap<Int, TrackDetail>()
    private val satelliteCache = HashMap<Int, TrackSatellite>()
    private val sessionCsvCache = HashMap<Int, String>()
    private val exportRunning = HashSet<Int>()
    private var filterTrack: Int? = null
    private var logFilterName: String? = null
    private var showingSessions = false
    private var showingLogs = false
    private var showingPerfRecords = false
    private var cloudSyncRunning = false
    private var autoCloudChecked = false
    private var detailsLogsFetchAttempted = false
    private val analysisPalette = intArrayOf(
        0xFFFF3B30.toInt(), 0xFF2979FF.toInt(), 0xFFFFD60A.toInt(),
        0xFF34C759.toInt(), 0xFFFF2D95.toInt(), 0xFF32D4FF.toInt(),
        0xFFFF9F0A.toInt(), 0xFFAF52DE.toInt(),
    )
    private data class LoadedData(
        val tracks: List<RaceTrack>,
        val sessions: List<RaceSession>,
        val logs: List<RaceLogEntry>,
        val traces: Map<Int, Map<Int, TraceData>>,
        val details: Map<Int, TrackDetail>,
        val satellites: Map<Int, TrackSatellite>,
        val perf: List<PerfRecord> = emptyList(),
        val satelliteError: String? = null,
    )

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_race)

        tvStatus = findViewById(R.id.tvRaceStatus)
        llList = findViewById(R.id.llRaceList)
        pbLoad = findViewById(R.id.pbRaceLoad)
        offlineMode = intent.getBooleanExtra(EXTRA_OFFLINE, false)

        findViewById<Button>(R.id.btnRaceNav).setOnClickListener { finish() }
        findViewById<Button>(R.id.btnRaceCloud).setOnClickListener {
            startActivity(Intent(this, SyncActivity::class.java)
                .putExtra(SyncActivity.EXTRA_UID, shareUid()))
        }
        findViewById<Button>(R.id.btnRacePublic).setOnClickListener {
            startActivityForResult(
                Intent(this, PublicTracksActivity::class.java)
                    .putExtra(PublicTracksActivity.EXTRA_UID, shareUid()),
                REQUEST_PUBLIC_TRACKS,
            )
        }
        findViewById<Button>(R.id.btnRaceAccount).setOnClickListener {
            startActivityForResult(Intent(this, CloudLoginActivity::class.java), REQUEST_CLOUD_LOGIN)
        }
        findViewById<Button>(R.id.btnRaceLoad).setOnClickListener { refreshCloud() }
        findViewById<Button>(R.id.btnRaceTracks).setOnClickListener {
            showingSessions = false
            showingLogs = false
            showingPerfRecords = false
            logFilterName = null
            renderTracks()
        }
        findViewById<Button>(R.id.btnRaceLogs).setOnClickListener {
            showingSessions = false
            showingLogs = true
            showingPerfRecords = false
            logFilterName = null
            renderLogs()
        }
        findViewById<Button>(R.id.btnRacePerf).setOnClickListener {
            showingSessions = false
            showingLogs = false
            showingPerfRecords = true
            renderPerfRecords()
        }

        if (offlineMode) {
            offlineModeUi()
            loadCachedSnapshot()
        } else if (LocalCache.hasCache(this)) {
            loadCachedSnapshot()
            maybeAutoRefreshCloud()
        } else if (localDb.summary().let { it.tracks > 0 || it.sessions > 0 }) {
            loadLocalData()
            maybeAutoRefreshCloud()
        } else {
            status("请登录云端并绑定设备 UID 后刷新云端数据")
            maybeAutoRefreshCloud()
        }
    }

    private fun maybeAutoRefreshCloud() {
        if (autoCloudChecked || offlineMode) return
        val token = CloudStore.token(this) ?: return
        if (shareUid().isBlank()) return
        autoCloudChecked = true
        refreshCloud(showUi = false)
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (resultCode != RESULT_OK) return
        when (requestCode) {
            REQUEST_SESSION_ANALYSIS -> if (localMode) loadLocalData() else loadCachedSnapshot()
            REQUEST_PUBLIC_TRACKS -> loadLocalData()
            REQUEST_CLOUD_LOGIN -> {
                autoCloudChecked = false
                val token = CloudStore.token(this)
                val u = shareUid()
                if (token != null && u.isNotBlank()) {
                    status("已登录 RaceBrick Cloud：${CloudStore.username(this)}，正在刷新云端…")
                    refreshCloud()
                } else {
                    status("已登录 ${CloudStore.username(this)}；请在 账户 / 同步 页绑定设备 UID")
                    loadCachedSnapshot()
                }
            }
        }
    }

    override fun onResume() {
        super.onResume()
        if (offlineMode) return
        if (localMode) {
            val updated = localDb.summary().updatedAt
            if (updated > localUpdatedAt) loadLocalData()
        }
        if (!autoCloudChecked && CloudStore.token(this) != null && shareUid().isNotBlank()) {
            maybeAutoRefreshCloud()
        }
    }

    override fun onPause() {
        super.onPause()
    }

    private fun satelliteForSession(s: RaceSession): TrackSatellite? {
        satelliteCache[s.trackSlot]?.let { return it }
        val t = tracks.firstOrNull { it.name == s.trackName } ?: return null
        return satelliteCache[t.id]
    }

    private fun trackForSession(s: RaceSession): RaceTrack? =
        tracks.firstOrNull { it.id == s.trackSlot }
            ?: tracks.firstOrNull { it.name == s.trackName }

    private fun styleStartLine(map: TrackMapView, t: RaceTrack, detail: TrackDetail? = null) {
        map.startF = t.startF.toFloat()
        map.widthM = (detail?.startWidthM ?: t.startWidthM).toFloat()
        map.trackLengthM = (detail?.lengthM ?: t.lengthM).toFloat()
        map.startOffsetM = (detail?.startOffsetM ?: t.startOffsetM).toFloat()
        map.reverse = t.reverse
    }

    private fun loadLocalData() {
        localMode = true
        status("正在读取 Local App 数据…")
        worker.execute {
            var deviceLogs: List<RaceLogEntry> = emptyList()
            var devicePerf: List<PerfRecord> = emptyList()
            runCatching {
                val trackEntities = localDb.tracks()
                val sessionEntities = localDb.sessions()
                val trackList = ArrayList<RaceTrack>()
                val details = HashMap<Int, TrackDetail>()
                for (e in trackEntities) {
                    val p = e.payload
                    val id = e.localKey.toIntOrNull() ?: continue
                    val sections = ArrayList<Double>()
                    p.optJSONArray("sections")?.let { a -> for (i in 0 until a.length()) sections += a.optDouble(i, 0.0) }
                    val points = localPoints(p)
                    val detail = localDetail(p, points) ?: continue
                    trackList += RaceTrack(
                        id = id,
                        name = p.optString("name", e.name),
                        geo = p.optBoolean("geo", detail.geoRef != null),
                        lengthM = p.optDouble("length_m", detail.lengthM),
                        sections = sections.size,
                        widthM = p.optDouble("width", 5.0),
                        startWidthM = p.optDouble("start_width", 5.0),
                        startF = p.optDouble("start_f", 0.0),
                        startOffsetM = p.optDouble("start_offset", 0.0),
                        reverse = p.optBoolean("reverse", false),
                        uuid = p.optString("uuid", e.uuid),
                        revision = p.optInt("version", 1),
                        revisionId = p.optString("revision_id", ""),
                    )
                    details[id] = detail
                }
                val sessionList = ArrayList<RaceSession>()
                val traces = HashMap<Int, Map<Int, TraceData>>()
                for (e in sessionEntities) {
                    val p = e.payload
                    val slot = e.localKey.toIntOrNull() ?: continue
                    val trackUuid = p.optString("track_uuid", "")
                    val track = trackList.firstOrNull { trackUuid.isNotBlank() && it.uuid == trackUuid }
                        ?: trackList.firstOrNull { it.id == p.optInt("track", -1) }
                    val lapTimes = ArrayList<Double>()
                    p.optJSONArray("lap_times")?.let { a -> for (i in 0 until a.length()) lapTimes += a.optDouble(i, 0.0) }
                    val trackPayload = trackEntities.firstOrNull {
                        it.uuid == trackUuid || (track != null && it.localKey == track.id.toString())
                    }?.payload
                    val lapTraces = localSessionTraces(e, trackPayload)
                    if (lapTraces.isNotEmpty()) traces[slot] = lapTraces
                    sessionList += RaceSession(
                        slot = slot,
                        id = p.optLong("id", 0L),
                        trackSlot = track?.id ?: p.optInt("track", -1),
                        trackName = p.optString("track_name", track?.name ?: ""),
                        startEpoch = p.optLong("start", 0L),
                        durationMs = p.optLong("duration_ms", 0L),
                        samples = p.optLong("samples", 0L),
                        laps = p.optInt("laps", lapTimes.size),
                        deletedLapMask = p.optInt("deleted_laps", 0),
                        lapTimes = lapTimes,
                        uuid = p.optString("session_uuid", e.uuid),
                        trackUuid = trackUuid,
                        trackRevisionId = p.optString("track_revision_id", ""),
                        trackVersion = p.optInt("track_version", 0),
                        endEpoch = p.optLong("end", 0L),
                        sampleSize = p.optInt("sample_size", 16),
                        lapIds = run {
                            val out = ArrayList<String>()
                            p.optJSONArray("lap_ids")?.let { a -> for (i in 0 until a.length()) out += a.optString(i, "") }
                            out
                        },
                    )
                }
                Triple(trackList, details, sessionList to traces)
            }.onSuccess { (t, d, s) ->
                main.post {
                    tracks = t
                    trackDetailCache.clear()
                    trackDetailCache.putAll(d)
                    sessions = s.first
                    traceCache.clear()
                    traceCache.putAll(s.second)
                    sessionLapCache.clear()
                    for (session in s.first) {
                        sessionLapCache[session.slot] = localLapDetails(
                            session, s.second[session.slot].orEmpty()
                        )
                    }
                    logs = deviceLogs
                    perfRecords = devicePerf
                    filterTrack = null
                    localMode = true
                    localUpdatedAt = localDb.summary().updatedAt
                    pbLoad.visibility = View.GONE
                    status("Local App：${tracks.size} Tracks / ${sessions.size} Race Logs")
                    renderTracks()
                    val gen = ++generation
                    loadSatellites(gen, tracks, trackDetailCache, false, null)
                }
            }.onFailure { e ->
                main.post {
                    localMode = false
                    fail("Local 数据读取失败：${e.message}")
                }
            }
        }
    }

    private fun localPoints(p: JSONObject): List<android.graphics.PointF> {
        val arr = p.optJSONArray("points") ?: return emptyList()
        val out = ArrayList<android.graphics.PointF>()
        var i = 0
        if (arr.length() > 0 && arr.opt(0) is JSONArray) {
            for (j in 0 until arr.length()) {
                val q = arr.optJSONArray(j) ?: continue
                if (q.length() >= 2) out += android.graphics.PointF(q.optDouble(0).toFloat(), q.optDouble(1).toFloat())
            }
        } else {
            while (i + 1 < arr.length()) {
                out += android.graphics.PointF(arr.optDouble(i).toFloat(), arr.optDouble(i + 1).toFloat())
                i += 2
            }
        }
        return out
    }

    private fun localDetail(p: JSONObject, points: List<android.graphics.PointF>): TrackDetail? {
        if (points.size < 2) return null
        val ns = p.optDouble("nscale", 0.0)
        val geo = if (p.optBoolean("geo", false) && ns > 1e-9) TrackGeoRef(
            p.optDouble("glat0", 0.0), p.optDouble("glon0", 0.0), ns,
            p.optDouble("nox", 0.0), p.optDouble("noy", 0.0),
        ) else null
        val sections = ArrayList<Double>()
        p.optJSONArray("sections")?.let { a -> for (i in 0 until a.length()) sections += a.optDouble(i, 0.0) }
        return TrackDetail(
            name = p.optString("name", ""),
            lengthM = p.optDouble("length_m", 0.0),
            widthM = p.optDouble("width", 5.0),
            startWidthM = p.optDouble("start_width", p.optDouble("width", 5.0)),
            startF = p.optDouble("start_f", 0.0),
            startOffsetM = p.optDouble("start_offset", 0.0),
            reverse = p.optBoolean("reverse", false),
            points = listOf(TrackMapView.Layer(points, 0xFF66E0D2.toInt())),
            geoRef = geo,
            sections = sections,
        )
    }

    private fun distanceMeters(lat1: Double, lon1: Double, lat2: Double, lon2: Double): Double {
        val kx = 111320.0 * kotlin.math.cos(Math.toRadians((lat1 + lat2) / 2.0))
        val dx = (lon2 - lon1) * kx
        val dy = (lat2 - lat1) * 111320.0
        return kotlin.math.hypot(dx, dy)
    }

    private fun correctTraceSpeeds(
        traces: Map<Int, TraceData>,
        laps: List<LapDetail>,
    ): Map<Int, TraceData> {
        if (traces.isEmpty()) return traces
        val out = LinkedHashMap<Int, TraceData>(traces.size)
        for ((lap, data) in traces) {
            val detail = laps.firstOrNull { it.lap == lap }
            if (detail == null || detail.distanceM <= 0.0 || detail.time <= 0.0 ||
                data.speeds.size < 2) {
                out[lap] = data
                continue
            }
            val rawAvg = data.speeds.sum() / data.speeds.size
            val actualAvg = detail.distanceM / detail.time * 3.6
            val ratio = if (rawAvg > 0.0) actualAvg / rawAvg else 0.0
            out[lap] = if (ratio > 2.5 && ratio < 5.0) {
                data.copy(speeds = data.speeds.map { it * ratio })
            } else {
                data
            }
        }
        return out
    }

    private fun correctLegacySpeed(speeds: MutableList<Double>, times: List<Long>, distM: Double) {
        if (speeds.size < 2 || times.size < 2 || distM <= 0.0) return
        val dt = (times.last() - times.first()) / 1000.0
        if (dt <= 0.0) return
        val rawAvg = speeds.sum() / speeds.size
        if (rawAvg <= 0.0) return
        val actualAvg = distM / dt * 3.6
        val ratio = actualAvg / rawAvg
        if (ratio > 2.5 && ratio < 5.0) {
            for (i in speeds.indices) speeds[i] = speeds[i] * ratio
        }
    }

    private fun localSessionTraces(
        e: SyncLocalDb.LocalEntity,
        track: JSONObject?,
        maxPoints: Int = 360,
    ): Map<Int, TraceData> {
        val file = e.blobPath?.let { File(it) } ?: return emptyMap()
        if (!file.isFile) return emptyMap()
        val csv = runCatching {
            GZIPInputStream(file.inputStream()).bufferedReader().use { it.readText() }
        }.getOrNull() ?: return emptyMap()
        val groups = LinkedHashMap<Int, MutableList<android.graphics.PointF>>()
        val speeds = HashMap<Int, MutableList<Double>>()
        val times = HashMap<Int, MutableList<Long>>()
        val distances = HashMap<Int, Double>()
        val prev = HashMap<Int, Pair<Double, Double>>()
        var lat0 = Double.NaN
        var lon0 = 0.0
        for (line in csv.lineSequence()) {
            val p = line.split(',')
            if (p.size < 7) continue
            val lap = p[2].trim().toIntOrNull() ?: continue
            if (lap <= 0) continue
            val elapsed = p[3].trim().toDoubleOrNull() ?: continue
            val lat = p[4].trim().toDoubleOrNull() ?: continue
            val lon = p[5].trim().toDoubleOrNull() ?: continue
            val kmh = (p[6].trim().toDoubleOrNull() ?: 0.0) * 3.6
            if (lat == 0.0 && lon == 0.0) continue
            if (lat0.isNaN()) { lat0 = lat; lon0 = lon }
            val q = localGeoNorm(track, lat, lon, lat0, lon0)
            prev[lap]?.let { (plat, plon) ->
                distances[lap] = (distances[lap] ?: 0.0) + distanceMeters(plat, plon, lat, lon)
            }
            prev[lap] = lat to lon
            groups.getOrPut(lap) { ArrayList() } += q
            speeds.getOrPut(lap) { ArrayList() } += kmh
            times.getOrPut(lap) { ArrayList() } += (elapsed * 1000.0).toLong()
        }
        for ((lap, sp) in speeds) {
            correctLegacySpeed(sp, times[lap].orEmpty(), distances[lap] ?: 0.0)
        }
        val out = LinkedHashMap<Int, TraceData>()
        for ((lap, pts) in groups) {
            if (pts.size < 2) continue
            val step = (pts.size / maxPoints.coerceAtLeast(2)).coerceAtLeast(1)
            val rp = ArrayList<android.graphics.PointF>()
            val rs = ArrayList<Double>()
            val rt = ArrayList<Long>()
            var i = 0
            while (i < pts.size) {
                rp += pts[i]
                speeds[lap]?.getOrNull(i)?.let { rs += it }
                times[lap]?.getOrNull(i)?.let { rt += it }
                i += step
            }
            if (rp.size >= 2) out[lap] = TraceData(rp, rs, rt)
        }
        return out
    }

    private fun parseCsvTraces(csv: String, maxPoints: Int = 4000): Map<Int, TraceData> {
        val groups = LinkedHashMap<Int, MutableList<android.graphics.PointF>>()
        val speeds = HashMap<Int, MutableList<Double>>()
        val times = HashMap<Int, MutableList<Long>>()
        val distances = HashMap<Int, Double>()
        val prev = HashMap<Int, Pair<Double, Double>>()
        var lat0 = Double.NaN
        var lon0 = 0.0
        for (line in csv.lineSequence()) {
            val p = line.split(',')
            if (p.size < 7) continue
            val lap = p[2].trim().toIntOrNull() ?: continue
            if (lap <= 0) continue
            val elapsed = p[3].trim().toDoubleOrNull() ?: continue
            val lat = p[4].trim().toDoubleOrNull() ?: continue
            val lon = p[5].trim().toDoubleOrNull() ?: continue
            val kmh = (p[6].trim().toDoubleOrNull() ?: 0.0) * 3.6
            if (lat == 0.0 && lon == 0.0) continue
            if (lat0.isNaN()) { lat0 = lat; lon0 = lon }
            val x = (lon - lon0) * 111320.0 * kotlin.math.cos(Math.toRadians(lat0))
            val y = (lat - lat0) * 111320.0
            prev[lap]?.let { (plat, plon) ->
                distances[lap] = (distances[lap] ?: 0.0) + distanceMeters(plat, plon, lat, lon)
            }
            prev[lap] = lat to lon
            groups.getOrPut(lap) { ArrayList() } += android.graphics.PointF(x.toFloat(), y.toFloat())
            speeds.getOrPut(lap) { ArrayList() } += kmh
            times.getOrPut(lap) { ArrayList() } += (elapsed * 1000.0).toLong()
        }
        for ((lap, sp) in speeds) {
            correctLegacySpeed(sp, times[lap].orEmpty(), distances[lap] ?: 0.0)
        }
        val out = LinkedHashMap<Int, TraceData>()
        for ((lap, pts) in groups) {
            if (pts.size < 2) continue
            val step = (pts.size / maxPoints.coerceAtLeast(2)).coerceAtLeast(1)
            val rp = ArrayList<android.graphics.PointF>()
            val rs = ArrayList<Double>()
            val rt = ArrayList<Long>()
            var i = 0
            while (i < pts.size) {
                rp += pts[i]
                speeds[lap]?.getOrNull(i)?.let { rs += it }
                times[lap]?.getOrNull(i)?.let { rt += it }
                i += step
            }
            if (rp.size >= 2) out[lap] = TraceData(rp, rs, rt)
        }
        return out
    }

    private fun localGeoNorm(track: JSONObject?, lat: Double, lon: Double, lat0: Double, lon0: Double): android.graphics.PointF {
        if (track != null && track.optBoolean("geo", false)) {
            val ns = track.optDouble("nscale", 0.0)
            if (ns > 1e-9) {
                val tl0 = track.optDouble("glat0", 0.0)
                val to0 = track.optDouble("glon0", 0.0)
                val mx = (lon - to0) * 111320.0 * kotlin.math.cos(Math.toRadians((lat + tl0) / 2.0))
                val my = (lat - tl0) * 111320.0
                return android.graphics.PointF(
                    (mx * ns + track.optDouble("nox", 0.0)).toFloat(),
                    (my * ns + track.optDouble("noy", 0.0)).toFloat(),
                )
            }
        }
        val x = (lon - lon0) * 111320.0 * kotlin.math.cos(Math.toRadians(lat0))
        val y = (lat - lat0) * 111320.0
        return android.graphics.PointF(x.toFloat(), y.toFloat())
    }

    private fun refreshCloud(showUi: Boolean = true) {
        if (cloudSyncRunning) return
        val token = CloudStore.token(this)
        if (token.isNullOrBlank()) {
            status("请先登录 RaceBrick Cloud 并绑定设备 UID")
            if (showUi) {
                toast("请先登录云端账号")
                startActivityForResult(Intent(this, CloudLoginActivity::class.java), REQUEST_CLOUD_LOGIN)
            }
            return
        }
        val uid = shareUid()
        if (uid.isBlank()) {
            status("请先绑定设备 UID（账户 / 同步页）")
            if (showUi) {
                toast("请先绑定设备 UID")
                startActivityForResult(Intent(this, CloudLoginActivity::class.java), REQUEST_CLOUD_LOGIN)
            }
            return
        }
        cloudSyncRunning = true
        if (showUi) {
            showBusy("刷新云端数据", "正在拉取云端快照（只读）…", progress = true)
            pbLoad.visibility = View.VISIBLE
            pbLoad.progress = 0
        }
        status("正在刷新云端数据 $uid…")
        cloudWorker.execute {
            runCatching {
                CloudSyncManager.pull(this, uid, token) { msg, pct ->
                    main.post {
                        if (!isFinishing && showUi) {
                            updateBusy(pct, msg)
                            pbLoad.progress = pct
                            status(msg)
                        }
                    }
                }
            }.onSuccess { r ->
                main.post {
                    cloudSyncRunning = false
                    autoCloudChecked = true
                    if (isFinishing) return@post
                    hideBusy()
                    pbLoad.visibility = View.GONE
                    status("云端已刷新：${r.tracks} 赛道 / ${r.sessions} Race Log / ${r.logs} 圈速 · 版本 ${r.dataVersion}")
                    toast("云端数据已刷新（只读缓存）")
                    loadCachedSnapshot()
                }
            }.onFailure { e ->
                main.post {
                    cloudSyncRunning = false
                    if (isFinishing) return@post
                    hideBusy()
                    pbLoad.visibility = View.GONE
                    if (LocalCache.hasCache(this)) {
                        loadCachedSnapshot()
                        fail("离线缓存（云端刷新失败：${e.message}）")
                    } else {
                        fail("云端刷新失败：${e.message}")
                    }
                }
            }
        }
    }

    private fun loadSatellites(
        gen: Int,
        loadedTracks: List<RaceTrack>,
        details: Map<Int, TrackDetail>,
        directBound: Boolean,
        internetNetwork: android.net.Network?,
    ) {
        val geo = loadedTracks.filter { details[it.id]?.geoRef != null }
        if (geo.isEmpty()) {
            finishSatelliteLoad(gen, 0, geo.size, "无 GPS 基准赛道")
            return
        }
        if (directBound && internetNetwork == null) {
            finishSatelliteLoad(gen, 0, geo.size, "直连 ESP 时没有可用的互联网网络")
            return
        }
        satelliteWorker.execute {
            var loaded = 0
            var error: String? = null
            for ((i, track) in geo.withIndex()) {
                if (gen != generation) return@execute
                val detail = details[track.id] ?: continue
                val sat = runCatching {
                    TrackSatelliteApi.load(detail, internetNetwork, SatelliteSource.current(this))
                }.onFailure {
                    if (error == null) error = it.message ?: "卫星图请求失败"
                }.getOrNull()
                if (sat == null) {
                    if (error == null) error = "卫星图解码失败"
                    break
                }
                val aligned = applySavedAlignment(track, detail, sat)
                loaded++
                main.post {
                    if (gen == generation) satelliteCache[track.id] = aligned
                }
                main.post {
                    if (gen != generation) return@post
                    val p = (65 + 35 * loaded / geo.size).coerceIn(65, 99)
                    pbLoad.visibility = View.VISIBLE
                    pbLoad.progress = p
                    updateBusy(p, "正在加载卫星图 $loaded/${geo.size}")
                    status("正在加载卫星图 $loaded/${geo.size}")
                }
            }
            main.post {
                if (gen != generation) return@post
                when {
                    showingLogs -> renderLogs()
                    showingSessions -> renderSessions()
                    showingPerfRecords -> renderPerfRecords()
                    else -> renderTracks()
                }
                finishSatelliteLoad(gen, loaded, geo.size, error)
            }
        }
    }

    private fun finishSatelliteLoad(gen: Int, loaded: Int, total: Int, error: String?) {
        if (gen != generation) return
        hideBusy()
        pbLoad.progress = 100
        val suffix = when {
            error != null -> "（$error）"
            total == 0 -> "（无 GPS 基准赛道）"
            else -> ""
        }
        status(
            "赛道 ${tracks.size} 条，原始场次 ${sessions.size} 条，圈速记录 ${logs.size} 条，卫星图 $loaded/$total 张$suffix" +
                if (localMode) " · Local App 缓存" else if (offlineMode) " · 离线缓存（只读）" else " · 云端只读"
        )
        main.postDelayed({ if (gen == generation) pbLoad.visibility = View.GONE }, 1200)
    }

    private fun renderTracks() {
        llList.removeAllViews()
        if (tracks.isEmpty()) {
            empty("没有赛道。登录并绑定设备 UID 后刷新云端数据，或等待设备直传赛道。")
            return
        }
        for (t in tracks) {
            val card = card()
            card.addView(title(t.name.ifBlank { "赛道 #${t.id}" }))
            card.addView(
                meta(
                    "${formatLength(t.lengthM)}  ·  起始线 ${String.format(Locale.US, "%.1f", t.startWidthM)}m  ·  " +
                        "起点 ${String.format(Locale.US, "%.1f", t.startF * 100)}%  ·  " +
                        (if (t.reverse) "CCW" else "CW") + "  ·  " +
                        if (t.geo) "有 GPS 基准" else "无 GPS 基准"
                )
            )
            val detail = trackDetailCache[t.id]
            if (detail != null) {
                val preview = TrackMapView(this).apply {
                    layoutParams = LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, dp(120),
                    ).apply { topMargin = dp(8) }
                    setLayers(detail.points)
                    styleStartLine(this, t, detail)
                    satelliteCache[t.id]?.let { setSatellite(TrackMapView.Satellite(it.bitmap, it.bounds)) }
                    setOnClickListener { showTrackPreview(t, detail) }
                }
                card.addView(preview)
            }
            if (t.geo && satelliteCache[t.id] == null) {
                val detail = trackDetailCache[t.id]
                card.addView(meta(
                    when {
                        detail == null -> "赛道详情读取失败"
                        detail.geoRef == null -> "该赛道缺少 GPS 基准，无法生成卫星图"
                        else -> "卫星图未加载，可点地图查看或稍后刷新"
                    },
                    warning = true,
                ))
            }
            card.addView(row(
                button("查看地图") { showTrackPreview(t, trackDetailCache[t.id]) },
                button("详情") { showTrackDetails(t) },
            ))
            card.addView(row(
                button("Race Log") { openTrackLogs(t) },
            ))
            llList.addView(card)
        }
    }

    private fun openTrackLogs(t: RaceTrack) {
        filterTrack = t.id
        showingSessions = false
        showingLogs = true
        logFilterName = t.name
        renderLogs()
    }

    private fun vehicleLogoRes(value: Int): Int = when (value and 0x0F) {
        0 -> R.drawable.vehicle_0
        1 -> R.drawable.vehicle_1
        2 -> R.drawable.vehicle_2
        3 -> R.drawable.vehicle_3
        4 -> R.drawable.vehicle_4
        else -> R.drawable.vehicle_5
    }

    private fun vehicleBadge(value: Int, sizeDp: Int = 26): ImageView = ImageView(this).apply {
        setImageResource(vehicleLogoRes(value))
        scaleType = ImageView.ScaleType.FIT_CENTER
        layoutParams = LinearLayout.LayoutParams(dp(sizeDp), dp(sizeDp)).apply {
            marginEnd = dp(6)
        }
    }

    private fun vehicleBadgeRow(value: Int, text: String): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(vehicleBadge(value))
            addView(TextView(this@RaceActivity).apply {
                this.text = text
                setTextColor(0xFFA9C4BE.toInt())
                textSize = 13f
            })
        }

    private fun sameTrackName(a: String, b: String): Boolean =
        a.trim().equals(b.trim(), ignoreCase = true)

    private fun vehicleLabel(value: Int): String = when (value and 0x0F) {
        0 -> "200cc"
        1 -> "SUPER 4T"
        2 -> "2T RACE"
        3 -> "RACE"
        4 -> "MOTO"
        5 -> "BIKE"
        else -> "Vehicle ${value and 0x0F}"
    }

    private fun sessionForLog(l: RaceLogEntry): RaceSession? {
        if (sessions.isEmpty()) return null
        fun diff(s: RaceSession) = kotlin.math.abs(s.durationMs / 1000.0 - l.durationS)
        val sameTrack = sessions.filter { sameTrackName(it.trackName, l.trackName) }
        val exact = sameTrack.filter { it.laps == l.laps }.minByOrNull { diff(it) }
        if (exact != null && diff(exact) <= 15.0) return exact
        val byName = sameTrack.minByOrNull { diff(it) }
        if (byName != null && diff(byName) <= 30.0) return byName
        sameTrack.singleOrNull()?.let { return it }
        val byLaps = sessions.filter { it.laps == l.laps }.minByOrNull { diff(it) }
        if (byLaps != null && diff(byLaps) <= 15.0) return byLaps
        sessions.filter { it.laps == l.laps }.singleOrNull()?.let { return it }
        return null
    }

    private fun showTrackDetails(t: RaceTrack) {
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(8), dp(20), 0)
        }
        content.addView(title(t.name.ifBlank { "赛道 #${t.id}" }))
        content.addView(meta(
            "${formatLength(t.lengthM)}  ·  起始线 ${String.format(Locale.US, "%.1f", t.startWidthM)}m" +
                "  ·  " + if (t.reverse) "CCW" else "CW"
        ))
        if (CloudStore.token(this) != null) {
            content.addView(row(button("公开 / 共享 Race Log") { beginTrackShare(t) }))
        }

        val trackLogs = logs.filter { sameTrackName(it.trackName, t.name) }
        content.addView(TextView(this).apply {
            text = "最快圈 · 按车型"
            setTextColor(0xFFF2B95C.toInt())
            textSize = 14f
            setTypeface(typeface, Typeface.BOLD)
            setPadding(0, dp(16), 0, dp(2))
        })

        data class BestRecord(val vehicle: Int, val log: RaceLogEntry, val seconds: Double)
        val records = trackLogs.groupBy { it.vehicle and 0x0F }.mapNotNull { (vehicle, entries) ->
            val timed = entries.mapNotNull { log ->
                val seconds = when {
                    log.hasBest && log.bestS > 0.0 -> log.bestS
                    else -> log.lapTimes.filter { it > 0.0 }.minOrNull()
                } ?: return@mapNotNull null
                BestRecord(vehicle, log, seconds)
            }
            timed.minByOrNull { it.seconds }
        }.sortedBy { it.seconds }

        val byVehicle = records.associateBy { it.vehicle }
        for (vehicle in 0..5) {
            val record = byVehicle[vehicle]
            val block = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(0, dp(10), 0, dp(10))
            }
            val head = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            head.addView(vehicleBadge(vehicle))
            head.addView(TextView(this).apply {
                text = vehicleLabel(vehicle)
                setTextColor(0xFF66E0D2.toInt())
                textSize = 15f
                setTypeface(typeface, Typeface.BOLD)
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            })
            head.addView(TextView(this).apply {
                text = if (record != null) formatLap(record.seconds) else "暂无 / None"
                setTextColor(
                    if (record != null) 0xFFFFD700.toInt() else 0xFF8A9A9A.toInt()
                )
                textSize = if (record != null) 16f else 13f
                setTypeface(typeface, Typeface.BOLD)
            })
            block.addView(head)
            if (record != null) {
                val raw = sessionForLog(record.log)
                if (raw != null) {
                    block.addView(meta(
                        "${record.log.date}  ·  ${record.log.laps} 圈  ·  " +
                            "最佳 L${record.log.bestIndex}  ·  点击打开该圈 RAW 分析"
                    ))
                    block.addView(row(button("打开 RAW 分析") {
                        showSessionAnalysis(raw, record.log.bestIndex)
                    }))
                } else {
                    block.addView(meta(
                        "${record.log.date}  ·  ${record.log.laps} 圈  ·  " +
                            "最快 ${formatLap(record.seconds)} · 暂无完整 RAW 数据"
                    ))
                }
            } else {
                block.addView(meta("暂无完整 RAW 数据"))
            }
            content.addView(block)
        }

        content.addView(TextView(this).apply {
            text = if (trackLogs.isEmpty()) {
                "该赛道暂无 Race Log；所有车型均显示为暂无。"
            } else {
                "暂无的车型表示没有可引用的完整 Race Log。"
            }
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(12), 0, dp(4))
        })
        val dialog = AlertDialog.Builder(this)
            .setTitle("赛道详情")
            .setView(ScrollView(this).apply { addView(content) })
            .setPositiveButton("关闭", null)
            .create()
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun shareUid(): String =
        LocalCache.uid(this)
            ?: runCatching { localDb.summary().uid }.getOrNull()
            ?: ""

    private fun beginTrackShare(t: RaceTrack) {
        val token = CloudStore.token(this)
        if (token.isNullOrBlank()) {
            toast("请先登录云端")
            showCloudAccount()
            return
        }
        val uid = shareUid()
        if (uid.isBlank()) {
            toast("没有设备 UID，请先绑定设备 UID")
            return
        }
        if (t.uuid.isBlank()) {
            toast("该赛道缺少 UUID，无法共享")
            return
        }
        showBusy("准备共享", "正在读取云端分享状态…", progress = true)
        cloudWorker.execute {
            runCatching { cloudApi.deviceSharing(uid, token) }.onSuccess { sharing ->
                main.post {
                    hideBusy()
                    if (isFinishing) return@post
                    val state = sharing.tracks.firstOrNull { it.trackUuid == t.uuid }
                    if (state == null) {
                        fail("云端没有找到该赛道；请先在设备端上传并刷新云端数据")
                        return@post
                    }
                    val related = relatedSessions(t, sharing)
                    if (!state.isPublic) {
                        confirm(
                            "公开赛道",
                            "公开后其他用户可以看到赛道坐标和起始线。是否公开「${t.name}」？",
                        ) {
                            publishTrackAndAskLogs(t, uid, token)
                        }
                    } else {
                        showLogShareDialog(t, uid, token, related)
                    }
                }
            }.onFailure { e ->
                main.post {
                    hideBusy()
                    fail("读取分享状态失败：${e.message}")
                }
            }
        }
    }

    private fun publishTrackAndAskLogs(
        t: RaceTrack,
        uid: String,
        token: String,
    ) {
        showBusy("公开赛道", "正在设置公开…")
        cloudWorker.execute {
            runCatching {
                cloudApi.shareTrackWithSessions(uid, t.uuid, true, emptyList(), false, token)
            }.onSuccess {
                main.post {
                    hideBusy()
                    toast("赛道已公开")
                    fetchAndShowLogs(t, uid, token)
                }
            }.onFailure { e ->
                main.post {
                    hideBusy()
                    fail("公开失败：${e.message}")
                }
            }
        }
    }

    private fun relatedSessions(t: RaceTrack, sharing: DeviceSharing): List<SharingSession> =
        sharing.sessions
            .filter {
                (it.trackUuid.isNotBlank() && it.trackUuid == t.uuid) ||
                    (it.trackUuid.isBlank() && sameTrackName(it.trackName, t.name))
            }
            .distinctBy { it.sessionUuid }

    private fun fetchAndShowLogs(t: RaceTrack, uid: String, token: String) {
        cloudWorker.execute {
            runCatching { cloudApi.deviceSharing(uid, token) }
                .onSuccess { sharing -> main.post {
                    val related = relatedSessions(t, sharing)
                    if (related.isEmpty()) toast("该赛道没有关联的 Race Log")
                    else showLogShareDialog(t, uid, token, related)
                } }
                .onFailure { e -> main.post {
                    toast("读取 Race Log 失败：${e.message}")
                } }
        }
    }

    private fun sessionVehicle(session: SharingSession): Int {
        if (session.vehicle >= 0) return session.vehicle
        val rawSession = sessions.firstOrNull { it.uuid == session.sessionUuid }
        if (rawSession != null) {
            for (log in logs) {
                if (sessionForLog(log)?.uuid == rawSession.uuid) return log.vehicle
            }
        }
        return logs.firstOrNull {
            sameTrackName(it.trackName, session.trackName) &&
                it.laps == session.lapCount
        }?.vehicle ?: -1
    }

    private fun showLogShareDialog(
        t: RaceTrack,
        uid: String,
        token: String,
        sessions: List<SharingSession>,
    ) {
        if (sessions.isEmpty()) {
            toast("该赛道没有关联的 Race Log")
            return
        }
        val ordered = sessions.sortedWith(compareBy({ it.startEpoch }, { it.localSlot }))
        val checks = LinkedHashMap<String, CheckBox>()
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(6), dp(16), dp(6))
        }
        body.addView(TextView(this).apply {
            text = "选择要同步共享到公开榜单的 Race Log；可以不选、单选或多选。"
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, 0, 0, dp(6))
        })
        for (session in ordered) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            val vehicle = sessionVehicle(session)
            if (vehicle >= 0) row.addView(vehicleBadge(vehicle, 22))
            val cb = CheckBox(this).apply {
                text = "${formatTime(session.startEpoch)}  ·  ${vehicleLabel(vehicle)}  ·  ${session.lapCount} 圈  ·  L${session.localSlot}"
                isChecked = session.lapsPublic
                setTextColor(0xFFE8F3F0.toInt())
            }
            checks[session.sessionUuid] = cb
            row.addView(cb)
            body.addView(row)
        }
        if (ordered.isEmpty()) {
            body.addView(TextView(this).apply {
                text = "没有关联的 Race Log。"
                setTextColor(0xFF8A9A9A.toInt())
                textSize = 12f
                setPadding(0, dp(8), 0, dp(8))
            })
        }
        val raw = CheckBox(this).apply {
            text = "同时公开选中 Race Log 的 RAW 数据"
            isChecked = ordered.any { it.lapsPublic && it.rawPublic }
            setTextColor(0xFFE0A040.toInt())
        }
        body.addView(raw)

        val dialog = AlertDialog.Builder(this)
            .setTitle("共享 Race Log")
            .setView(ScrollView(this).apply { addView(body) })
            .setNegativeButton("取消", null)
            .setNeutralButton("撤回公开", null)
            .setPositiveButton("保存共享", null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val choices = ordered.mapNotNull { session ->
                    val cb = checks[session.sessionUuid]
                    if (cb?.isChecked == true) {
                        ShareSessionChoice(
                            session.sessionUuid, true, raw.isChecked,
                            sessionVehicle(session),
                        )
                    } else null
                }
                showBusy("更新共享", "正在保存 Race Log 授权…")
                cloudWorker.execute {
                    runCatching {
                        cloudApi.shareTrackWithSessions(
                            uid, t.uuid, true, choices, true, token,
                        )
                    }.onSuccess {
                        main.post {
                            hideBusy()
                            dialog.dismiss()
                            toast(if (choices.isEmpty()) "已公开赛道，未共享 Race Log" else "Race Log 共享已更新")
                        }
                    }.onFailure { e ->
                        main.post {
                            hideBusy()
                            toast("共享失败：${e.message}")
                        }
                    }
                }
            }
            dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener {
                dialog.dismiss()
                confirm("撤回公开", "撤回后公开目录和公开圈速榜单都会移除。确定？") {
                    showBusy("撤回公开", "正在撤回…")
                    cloudWorker.execute {
                        runCatching {
                            cloudApi.shareTrackWithSessions(uid, t.uuid, false, emptyList(), true, token)
                        }.onSuccess {
                            main.post { hideBusy(); toast("已撤回公开") }
                        }.onFailure { e ->
                            main.post { hideBusy(); toast("撤回失败：${e.message}") }
                        }
                    }
                }
            }
        }
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun sessionMetaLine(s: RaceSession): String {
        val base = "${formatTime(s.startEpoch)}  ·  ${formatDuration(s.durationMs)}  ·  " +
            "${s.laps} 圈  ·  ${s.samples} 点"
        val code = syncCode(s.uuid) ?: return base
        return "$base  ·  SYNC $code"
    }

    private fun renderSessions() {
        llList.removeAllViews()
        val filter = filterTrack
        val trackName = tracks.firstOrNull { it.id == filter }?.name
        val visible = if (filter == null) sessions else sessions.filter {
            it.trackSlot == filter || (trackName != null && it.trackName == trackName)
        }
        if (filter != null) {
            val header = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            val name = tracks.firstOrNull { it.id == filter }?.name ?: "赛道 #$filter"
            header.addView(
                TextView(this).apply {
                    text = "筛选：$name"
                    setTextColor(0xFFF2B95C.toInt())
                    textSize = 13f
                    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                }
            )
            header.addView(
                button("显示全部") {
                    filterTrack = null
                    renderSessions()
                }
            )
            llList.addView(header)
        }
        if (visible.isEmpty()) {
            empty(
                if (filter == null) "没有 Race Log。设备端进入 RACE 并在 GPS 有定位后开始比赛，结束后会自动保存完整记录。"
                else "这条赛道还没有 Race Log。"
            )
            return
        }
        for (s in visible.sortedByDescending { it.startEpoch }) {
            val card = card()
            val displayName = tracks.firstOrNull { it.id == s.trackSlot }?.name
                ?: s.trackName.ifBlank { "赛道 #${s.trackSlot}" }
            card.addView(title(displayName))
            card.addView(meta(sessionMetaLine(s)))
            val preview = traceCache[s.slot]
            if (preview != null && preview.isNotEmpty()) {
                card.addView(TrackMapView(this).apply {
                    layoutParams = LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, dp(130),
                    ).apply { topMargin = dp(8) }
                    val cols = intArrayOf(
                        0xFF66E0D2.toInt(), 0xFFFFB74D.toInt(), 0xFF8B5CF6.toInt(),
                        0xFF5ED6A3.toInt(), 0xFFFF6B9A.toInt(), 0xFF42A5F5.toInt(),
                    )
                    setLayers(preview.entries.sortedBy { it.key }.mapIndexed { i, e ->
                        TrackMapView.Layer(e.value.points, cols[i % cols.size], "L${e.key}")
                    })
                    trackForSession(s)?.let { styleStartLine(this, it) }
                    attachSessionSatellite(s, this)
                })
            }
            if (s.deletedLapMask != 0) {
                card.addView(meta("已删除圈：${deletedLaps(s)}", warning = true))
            }
            card.addView(
                row(button("分析") { showSessionAnalysis(s) })
            )
            card.addView(
                row(
                    button("导出 CSV") { exportSession(s) },
                )
            )
            llList.addView(card)
        }
    }

    private fun buildSessionCard(s: RaceSession): LinearLayout {
        val card = card()
        val displayName = tracks.firstOrNull { it.id == s.trackSlot }?.name
            ?: s.trackName.ifBlank { "赛道 #${s.trackSlot}" }
        card.addView(title(displayName))
        card.addView(meta(sessionMetaLine(s)))
        val preview = traceCache[s.slot]
        if (preview != null && preview.isNotEmpty()) {
            card.addView(TrackMapView(this).apply {
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(130),
                ).apply { topMargin = dp(8) }
                val cols = intArrayOf(
                    0xFF66E0D2.toInt(), 0xFFFFB74D.toInt(), 0xFF8B5CF6.toInt(),
                    0xFF5ED6A3.toInt(), 0xFFFF6B9A.toInt(), 0xFF42A5F5.toInt(),
                )
                setLayers(preview.entries.sortedBy { it.key }.mapIndexed { i, e ->
                    TrackMapView.Layer(e.value.points, cols[i % cols.size], "L${e.key}")
                })
                trackForSession(s)?.let { styleStartLine(this, it) }
                attachSessionSatellite(s, this)
            })
        }
        if (s.deletedLapMask != 0) {
            card.addView(meta("已删除圈：${deletedLaps(s)}", warning = true))
        }
        card.addView(row(button("分析") { showSessionAnalysis(s) }))
        card.addView(
            row(
                button("导出 CSV") { exportSession(s) },
            )
        )
        return card
    }

    private fun perfModeLabel(r: PerfRecord): String = when (r.mode) {
        0 -> "0-100"
        1 -> "100-0"
        else -> "${r.speedA}-${r.speedB}"
    }

    private fun renderPerfRecords() {
        llList.removeAllViews()
        empty("Performance 数据仅在设备端保存，服务器暂不提供；云端只读模式暂不支持查看或修改。")
    }

    private fun showPerfRecord(r: PerfRecord) {
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), 0)
        }
        content.addView(title(r.car.ifBlank { "unknown" }))
        content.addView(meta(
            "${perfModeLabel(r)} km/h  ·  ${formatLap(r.seconds)}  ·  " +
                String.format(Locale.US, "%.0f m", r.distanceM)
        ))
        content.addView(PerfCurveView(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(280),
            ).apply { topMargin = dp(10) }
            setData(r.samples)
        })
        val dialog = AlertDialog.Builder(this)
            .setTitle("Performance Record")
            .setView(ScrollView(this).apply { addView(content) })
            .setPositiveButton("关闭", null)
            .create()
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun renamePerfRecord(r: PerfRecord) {
        toast("修改车型已停用，请在设备端操作")
    }

    private fun renderLogs() {
        llList.removeAllViews()
        val filter = logFilterName
        val visible = if (filter == null) {
            sessions
        } else {
            sessions.filter {
                sameTrackName(it.trackName, filter) || it.trackSlot == filterTrack
            }
        }
        if (filter != null) {
            val header = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(0, 0, 0, dp(8))
            }
            header.addView(TextView(this).apply {
                text = "赛道：${filter.ifBlank { "未命名" }}"
                setTextColor(0xFFF2B95C.toInt())
                textSize = 13f
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            })
            header.addView(button("显示全部") {
                logFilterName = null
                filterTrack = null
                renderLogs()
            })
            llList.addView(header)
        }
        if (visible.isEmpty()) {
            empty(
                if (filter == null) "没有 Race Log RAW 记录。RaceBrick 保存的原始场次会显示在这里。"
                else "该赛道暂无 Race Log RAW 记录。"
            )
            return
        }
        val groups = visible.groupBy { it.trackName.ifBlank { "未命名赛道" } }
        for ((trackName, rawSessions) in groups) {
            if (filter == null) {
                llList.addView(TextView(this).apply {
                    text = trackName
                    setTextColor(0xFF66E0D2.toInt())
                    textSize = 14f
                    setTypeface(typeface, Typeface.BOLD)
                    setPadding(dp(4), dp(10), dp(4), dp(4))
                })
            }
            for (s in rawSessions.sortedByDescending { it.startEpoch }) {
                llList.addView(buildSessionCard(s))
            }
        }
    }

    private fun associateLog(l: RaceLogEntry) {
        toast("Race Log 关联已停用，请在设备端操作")
    }

    private fun showLogDetail(l: RaceLogEntry) {
        val dialog = buildLogDetailDialog(RaceLogDetail(l, logTraceCache[l.index].orEmpty()))
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun buildLogDetailDialog(d: RaceLogDetail): AlertDialog {
        val l = d.entry
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), 0)
        }
        content.addView(vehicleBadgeRow(l.vehicle, "车型 ${vehicleLabel(l.vehicle)}"))
        val sync = sessionForLog(l)?.uuid?.let { syncCode(it) }
        content.addView(meta("${l.date}  ·  ${l.laps} 圈" + if (sync != null) "  ·  SYNC $sync" else ""))
        if (d.trace.isNotEmpty()) {
            content.addView(TrackMapView(this).apply {
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(220),
                ).apply { topMargin = dp(6) }
                setLayers(listOf(TrackMapView.Layer(d.trace, 0xFFFFD700.toInt(), "BEST")))
                tracks.firstOrNull { it.name == l.trackName }?.let { tr ->
                    styleStartLine(this, tr)
                    satelliteCache[tr.id]?.let { setSatellite(TrackMapView.Satellite(it.bitmap, it.bounds)) }
                }
            })
            content.addView(meta("Race Log 保存的是最佳圈轨迹（L${l.bestIndex}）。"))
        }
        if (l.lapTimes.isEmpty()) {
            content.addView(meta("该 Race Log 没有保存圈速。"))
        } else {
            for ((i, t) in l.lapTimes.withIndex()) {
                val lap = i + 1
                val best = l.hasBest && lap == l.bestIndex
                content.addView(TextView(this).apply {
                    text = "第 $lap 圈   ${formatLap(t)}${if (best) "   BEST" else ""}"
                    setTextColor(if (best) 0xFFFFD700.toInt() else 0xFFF0F6F4.toInt())
                    textSize = 14f
                    setTypeface(typeface, if (best) Typeface.BOLD else Typeface.NORMAL)
                    setPadding(0, dp(6), 0, dp(6))
                })
            }
        }
        return AlertDialog.Builder(this)
            .setTitle("Race Log 详情")
            .setView(ScrollView(this).apply { addView(content) })
            .setPositiveButton("关闭", null)
            .create()
    }

    private fun analysisColors(selected: Set<Int>): Map<Int, Int> {
        val order = selected.sorted()
        val pal = when (order.size) {
            2 -> intArrayOf(0xFFFF3B30.toInt(), 0xFF2979FF.toInt())
            3 -> intArrayOf(0xFFFF3B30.toInt(), 0xFFFFD60A.toInt(), 0xFF2979FF.toInt())
            else -> analysisPalette
        }
        return order.mapIndexed { i, lap -> lap to pal[i % pal.size] }.toMap()
    }

    private fun analysisTextOn(color: Int): Int {
        val r = Color.red(color) / 255.0
        val g = Color.green(color) / 255.0
        val b = Color.blue(color) / 255.0
        return if (0.299 * r + 0.587 * g + 0.114 * b > 0.62) 0xFF101010.toInt()
        else 0xFFFFFFFF.toInt()
    }

    private fun traceDistanceM(data: TraceData): Double {
        var d = 0.0
        val n = minOf(data.speeds.size, data.times.size)
        for (i in 1 until n) {
            val dt = (data.times[i] - data.times[i - 1]) / 1000.0
            if (dt <= 0.0 || dt > 10.0) continue
            d += (data.speeds[i] + data.speeds[i - 1]) * 0.5 / 3.6 * dt
        }
        return d
    }

    private fun localLapDetails(s: RaceSession, traces: Map<Int, TraceData>): List<LapDetail> {
        val maxLap = maxOf(s.laps, s.lapTimes.size, traces.keys.maxOrNull() ?: 0)
        if (maxLap <= 0) return emptyList()
        val out = ArrayList<LapDetail>()
        for (lap in 1..maxLap) {
            val data = traces[lap]
            val samples = data?.speeds?.size?.toLong() ?: 0L
            val traceTime = data?.times?.let {
                if (it.size >= 2) (it.last() - it.first()) / 1000.0 else 0.0
            } ?: 0.0
            val time = s.lapTimes.getOrNull(lap - 1)?.takeIf { it > 0.0 } ?: traceTime
            if (time <= 0.0 && data == null) continue
            val speeds = data?.speeds.orEmpty()
            val avg = if (speeds.isNotEmpty()) speeds.average() else 0.0
            val max = if (speeds.isNotEmpty()) speeds.maxOrNull() ?: 0.0 else 0.0
            val deleted = s.deletedLapMask and (1 shl (lap - 1)) != 0
            out += LapDetail(
                lap = lap,
                time = time,
                samples = samples,
                distanceM = data?.let { traceDistanceM(it) } ?: 0.0,
                avgKmh = avg,
                maxKmh = max,
                deleted = deleted,
            )
        }
        return out
    }

    private fun analysisLapTime(s: RaceSession, laps: List<LapDetail>, lap: Int): Double =
        laps.firstOrNull { it.lap == lap && it.time > 0.0 }?.time
            ?: s.lapTimes.getOrNull(lap - 1)
            ?: 0.0

    private fun chartSeries(
        lap: Int,
        color: Int,
        data: TraceData,
        lapDetail: LapDetail?,
        axis: Int,
    ): LapSpeedChartView.Series? {
        val n = minOf(data.speeds.size, data.times.size)
        if (n < 2) return null
        val x = FloatArray(n)
        if (axis == LapSpeedChartView.AXIS_TIME) {
            val t0 = data.times[0]
            for (i in 0 until n) x[i] = ((data.times[i] - t0).coerceAtLeast(0L)) / 1000f
            if (x[n - 1] <= 0f) {
                val lapTime = lapDetail?.time ?: 0.0
                for (i in 0 until n) x[i] = (lapTime * i / (n - 1)).toFloat()
            }
        } else {
            var dist = 0.0
            for (i in 1 until n) {
                val dt = ((data.times[i] - data.times[i - 1]).coerceAtLeast(0L)) / 1000.0
                if (dt <= 0.0 || dt > 10.0) continue
                val avg = (data.speeds[i] + data.speeds[i - 1]) * 0.5 / 3.6
                dist += avg * dt
                x[i] = dist.toFloat()
            }
            if (dist <= 0.0 && data.points.size >= 2) {
                val m = minOf(data.points.size, n)
                var d = 0.0
                for (i in 1 until m) {
                    val dx = data.points[i].x - data.points[i - 1].x
                    val dy = data.points[i].y - data.points[i - 1].y
                    d += kotlin.math.hypot(dx.toDouble(), dy.toDouble())
                    x[i] = d.toFloat()
                }
                for (i in m until n) x[i] = x[m - 1]
                dist = d
                val target = lapDetail?.distanceM ?: 0.0
                if (dist > 0.0 && target > 0.0) {
                    val scale = target / dist
                    for (i in 0 until n) x[i] = (x[i] * scale).toFloat()
                }
            }
            if (x[n - 1] <= 0f) return null
        }
        var maxIndex = 0
        var maxSpeed = data.speeds[0]
        for (i in 1 until n) {
            if (data.speeds[i] > maxSpeed) {
                maxSpeed = data.speeds[i]
                maxIndex = i
            }
        }
        if (maxSpeed <= 0.0) return null
        return LapSpeedChartView.Series(
            lap = lap,
            color = color,
            x = x,
            speed = FloatArray(n) { data.speeds[it].toFloat() },
            maxIndex = maxIndex,
            maxSpeed = maxSpeed.toFloat(),
        )
    }

    private fun localAnalysisTraces(s: RaceSession): Map<Int, TraceData> {
        val entity = localDb.sessions().firstOrNull { it.localKey == s.slot.toString() }
            ?: return emptyMap()
        val track = localDb.tracks().firstOrNull {
            it.uuid == s.trackUuid || it.localKey == s.trackSlot.toString()
        }?.payload
        return localSessionTraces(entity, track, 4000)
    }

    private fun showSessionAnalysis(s: RaceSession, initialLap: Int? = null) {
        status("正在准备速度分析…")
        showBusy("正在加载分析", "正在读取圈速和轨迹，请稍候…")
        val cachedLaps = sessionLapCache[s.slot].orEmpty()
        val cachedTraces = traceCache[s.slot].orEmpty()
        worker.execute {
            runCatching {
                val laps = cachedLaps.ifEmpty {
                    s.lapTimes.mapIndexed { i, t ->
                        LapDetail(i + 1, t, 0, 0.0, 0.0, 0.0, false)
                    }
                }
                val traces = if (localMode) {
                    localAnalysisTraces(s).ifEmpty { cachedTraces }
                } else {
                    cachedTraces
                }
                val effectiveLaps = laps.ifEmpty { localLapDetails(s, traces) }
                Triple(effectiveLaps, traces, s)
            }.onSuccess { (laps, traces, session) ->
                main.post {
                    hideBusy()
                    if (isFinishing) return@post
                    if (traces.isEmpty()) {
                        fail("没有可用的速度数据")
                    } else {
                        LapAnalysisStore.payload = LapAnalysisStore.Payload(
                            session = session,
                            laps = laps,
                            traces = correctTraceSpeeds(traces, laps),
                            track = trackForSession(session),
                            satellite = satelliteForSession(session),
                            base = "",
                            localMode = localMode,
                            offlineMode = offlineMode,
                            initialLap = initialLap,
                        )
                        startActivityForResult(
                            Intent(this, LapAnalysisActivity::class.java),
                            REQUEST_SESSION_ANALYSIS,
                        )
                    }
                }
            }.onFailure { e -> main.post {
                hideBusy()
                fail("分析读取失败：${e.message}")
            } }
        }
    }

    private fun buildAnalysisDialog(
        s: RaceSession,
        laps: List<LapDetail>,
        traces: Map<Int, TraceData>,
    ): AlertDialog {
        val usable = traces.filterValues { it.speeds.size >= 2 && it.times.size >= 2 }
        if (usable.isEmpty()) {
            return AlertDialog.Builder(this)
                .setTitle(Lang.tr("速度分析"))
                .setMessage(Lang.tr("没有可用的速度数据"))
                .setPositiveButton(Lang.tr("关闭"), null)
                .create()
        }
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), 0)
        }
        content.addView(meta(
            "${s.trackName.ifBlank { "RaceBrick" }}  ·  ${s.laps} 圈  ·  速度 / 距离"
        ))
        val best = laps.filter { !it.deleted && it.time > 0.0 }.minByOrNull { it.time }?.lap
            ?: s.lapTimes.indices.minByOrNull { s.lapTimes[it] }?.plus(1)

        var axis = LapSpeedChartView.AXIS_DISTANCE
        val selected = LinkedHashSet(usable.keys.sorted())
        val colors = HashMap<Int, Int>()
        val checkViews = LinkedHashMap<Int, CheckBox>()
        val chart = LapSpeedChartView(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(300),
            ).apply { topMargin = dp(4) }
        }
        val cursorInfo = TextView(this).apply {
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(6), 0, 0)
            text = Lang.tr("拖动图表查看各圈速度")
        }
        val legend = TextView(this).apply {
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(6), 0, dp(4))
        }

        fun seriesFor(sel: Set<Int>): List<LapSpeedChartView.Series> {
            val cmap = analysisColors(sel)
            colors.clear()
            colors.putAll(cmap)
            return sel.sorted().mapNotNull { lap ->
                val data = usable[lap] ?: return@mapNotNull null
                chartSeries(
                    lap, cmap[lap] ?: analysisPalette[0], data,
                    laps.firstOrNull { it.lap == lap }, axis,
                )
            }
        }

        fun updateLegend(series: List<LapSpeedChartView.Series>) {
            val sb = SpannableStringBuilder()
            for (seriesItem in series) {
                val color = colors[seriesItem.lap] ?: analysisPalette[0]
                val start = sb.length
                sb.append("L${seriesItem.lap}")
                sb.setSpan(ForegroundColorSpan(color), start, sb.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                if (seriesItem.lap == best) {
                    sb.setSpan(StyleSpan(Typeface.BOLD), start, sb.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                }
                val t = analysisLapTime(s, laps, seriesItem.lap)
                val timeText = if (t > 0.0) formatLap(t) else "—"
                val top = usable[seriesItem.lap]?.speeds?.maxOrNull() ?: 0.0
                sb.append("  $timeText  MAX %.0f km/h\n".format(top))
            }
            legend.text = sb
        }

        fun updateChecks() {
            for ((lap, cb) in checkViews) {
                val on = selected.contains(lap)
                val c = colors[lap] ?: 0xFF62727A.toInt()
                val fill = if (on) (c and 0x00FFFFFF) or 0x66000000 else 0x332F3A40
                cb.background = GradientDrawable().apply {
                    cornerRadius = dp(5).toFloat()
                    setColor(fill)
                    if (lap == best) setStroke(dp(2), 0xFF8B5CF6.toInt())
                }
                cb.setTextColor(if (on) analysisTextOn(c) else 0xFF8A9A9A.toInt())
                cb.setTypeface(Typeface.DEFAULT, if (lap == best) Typeface.BOLD else Typeface.NORMAL)
                cb.buttonTintList = ColorStateList.valueOf(
                    if (on) analysisTextOn(c) else 0xFF8A9A9A.toInt()
                )
                cb.setPadding(dp(8), dp(3), dp(8), dp(3))
            }
        }

        fun refreshChart() {
            val series = seriesFor(selected)
            chart.setSeries(series, axis)
            updateChecks()
            updateLegend(series)
        }

        chart.onCursor = { cursor ->
            if (cursor == null) {
                cursorInfo.text = Lang.tr("拖动图表查看各圈速度")
            } else {
                val sb = SpannableStringBuilder()
                sb.append(chart.formatAxis(cursor.x))
                for ((lap, speed) in cursor.values) {
                    sb.append("   ")
                    val start = sb.length
                    sb.append("L$lap %.0f km/h".format(speed))
                    sb.setSpan(
                        ForegroundColorSpan(colors[lap] ?: analysisPalette[0]),
                        start, sb.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE,
                    )
                }
                cursorInfo.text = sb
            }
        }

        val axisRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, 0)
        }
        var updateAxisButtons: () -> Unit = {}
        val btnDistance = Button(this).apply {
            text = Lang.tr("距离")
            textSize = 12f
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(10), dp(5), dp(10), dp(5))
            setBackgroundResource(R.drawable.btn_secondary)
            backgroundTintList = null
            setOnClickListener {
                axis = LapSpeedChartView.AXIS_DISTANCE
                refreshChart()
                updateAxisButtons()
            }
        }
        val btnTime = Button(this).apply {
            text = Lang.tr("时间")
            textSize = 12f
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(10), dp(5), dp(10), dp(5))
            setBackgroundResource(R.drawable.btn_secondary)
            backgroundTintList = null
            setOnClickListener {
                axis = LapSpeedChartView.AXIS_TIME
                refreshChart()
                updateAxisButtons()
            }
        }
        updateAxisButtons = {
            val active = 0xFF66E0D2.toInt()
            val idle = 0xFF8A9A9A.toInt()
            btnDistance.setTextColor(if (axis == LapSpeedChartView.AXIS_DISTANCE) active else idle)
            btnTime.setTextColor(if (axis == LapSpeedChartView.AXIS_TIME) active else idle)
        }
        axisRow.addView(btnDistance, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        axisRow.addView(btnTime, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        content.addView(axisRow)

        val checks = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(4), 0, dp(2))
        }
        for (lap in usable.keys.sorted()) {
            checks.addView(CheckBox(this).apply {
                text = "L$lap"
                textSize = 12f
                isChecked = true
                checkViews[lap] = this
                setOnCheckedChangeListener { _, checked ->
                    if (checked) selected.add(lap) else selected.remove(lap)
                    refreshChart()
                }
            })
        }
        content.addView(HorizontalScrollView(this).apply { addView(checks) })
        content.addView(chart)
        content.addView(cursorInfo)
        content.addView(legend)
        content.addView(meta(Lang.tr("拖动图表查看各圈速度，多圈颜色与上方选择一致。")))

        btnDistance.performClick()
        updateAxisButtons()
        refreshChart()
        val scroll = ScrollView(this).apply { addView(content) }
        return AlertDialog.Builder(this)
            .setTitle(Lang.tr("速度分析"))
            .setView(scroll)
            .setPositiveButton(Lang.tr("关闭"), null)
            .create()
    }

    private fun attachSessionSatellite(s: RaceSession, map: TrackMapView) {
        val t = trackForSession(s) ?: return
        val cached = satelliteCache[t.id]
        if (cached != null) {
            map.setSatellite(TrackMapView.Satellite(cached.bitmap, cached.bounds))
            return
        }
        val detail = trackDetailCache[t.id] ?: return
        satelliteWorker.execute {
            val sat = runCatching {
                TrackSatelliteApi.load(detail, null, SatelliteSource.current(this))
            }.getOrNull() ?: return@execute
            val aligned = applySavedAlignment(t, detail, sat)
            main.post {
                satelliteCache[t.id] = aligned
                map.setSatellite(TrackMapView.Satellite(aligned.bitmap, aligned.bounds))
            }
        }
    }

    private fun showSessionDetail(summary: RaceSession) {
        val cachedLaps = sessionLapCache[summary.slot].orEmpty()
        val rawTraces = traceCache[summary.slot].orEmpty()
        val laps = cachedLaps.ifEmpty { localLapDetails(summary, rawTraces) }
        val traces = correctTraceSpeeds(rawTraces, laps)
        val dialog = buildDetailDialog(summary, laps, traces)
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun parseSessionTraces(data: ByteArray): Map<Int, List<android.graphics.PointF>> {
        val text = String(data, Charsets.UTF_8)
        val grouped = LinkedHashMap<Int, MutableList<android.graphics.PointF>>()
        var lat0 = Double.NaN
        var lon0 = 0.0
        for (line in text.lineSequence()) {
            val p = line.split(',')
            if (p.size < 7) continue
            val lap = p[2].trim().toIntOrNull() ?: continue
            val lat = p[4].trim().toDoubleOrNull() ?: continue
            val lon = p[5].trim().toDoubleOrNull() ?: continue
            if (lat == 0.0 && lon == 0.0) continue
            if (lat0.isNaN()) { lat0 = lat; lon0 = lon }
            val x = (lon - lon0) * 111320.0 * kotlin.math.cos(Math.toRadians(lat0))
            val y = (lat - lat0) * 111320.0
            grouped.getOrPut(lap) { ArrayList() } += android.graphics.PointF(x.toFloat(), y.toFloat())
        }
        val out = LinkedHashMap<Int, List<android.graphics.PointF>>()
        for ((lap, pts) in grouped) {
            if (pts.size < 2) continue
            val step = (pts.size / 360).coerceAtLeast(1)
            val reduced = ArrayList<android.graphics.PointF>(360)
            var i = 0
            while (i < pts.size) { reduced += pts[i]; i += step }
            if (reduced.last() !== pts.last()) reduced += pts.last()
            out[lap] = reduced
        }
        return out
    }

    private fun shapes(
        selected: Set<Int>,
        traces: Map<Int, TraceData>,
        colors: IntArray,
        best: Int?,
    ): List<TrackMapView.Layer> {
        val layers = ArrayList<TrackMapView.Layer>()
        for ((idx, lap) in traces.keys.sorted().withIndex()) {
            if (lap !in selected) continue
            val data = traces[lap] ?: continue
            layers += TrackMapView.Layer(
                data.points,
                if (lap == best) 0xFFFFD700.toInt() else colors[idx % colors.size],
                "L$lap",
            )
        }
        return layers
    }

    private fun accelerationSegments(data: TraceData): IntArray? {
        val points = data.points
        val speeds = data.speeds
        val times = data.times
        if (points.size < 2 || speeds.size < 2 || times.size < 2) return null
        val neutral = 0xFF62727A.toInt()
        val out = IntArray(points.size - 1) { neutral }
        val n = minOf(points.size, speeds.size, times.size)
        for (i in 1 until n) {
            val dt = (times[i] - times[i - 1]) / 1000.0
            if (dt <= 0.0) continue
            val a = (speeds[i] - speeds[i - 1]) / dt
            out[i - 1] = when {
                a > 2.0 -> 0xFF00E676.toInt()
                a > 0.7 -> 0xFF2E7D32.toInt()
                a < -2.0 -> 0xFFFF1744.toInt()
                a < -0.7 -> 0xFFB71C1C.toInt()
                else -> neutral
            }
        }
        return out
    }

    private fun maxSpeedMarker(data: TraceData): TrackMapView.Marker? {
        if (data.points.isEmpty() || data.speeds.isEmpty()) return null
        val n = minOf(data.points.size, data.speeds.size)
        if (n <= 0) return null
        var idx = 0
        for (i in 1 until n) if (data.speeds[i] > data.speeds[idx]) idx = i
        return TrackMapView.Marker(
            data.points[idx], 0xFFFFB300.toInt(),
            String.format(Locale.US, "MAX %.0f km/h", data.speeds[idx]),
        )
    }

    private fun buildDetailDialog(
        s: RaceSession,
        laps: List<LapDetail>,
        traces: Map<Int, TraceData>,
    ): AlertDialog {
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(8), dp(20), 0)
        }
        content.addView(meta(sessionMetaLine(s)))
        val usable = laps.filter { !it.deleted && it.time > 0 }
        val candidates = usable.filter { traces.isEmpty() || traces.containsKey(it.lap) }
        val best = candidates.ifEmpty { usable }.minByOrNull { it.time }?.lap
        if (traces.isNotEmpty()) {
            val map = TrackMapView(this).apply {
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(220),
                )
                trackForSession(s)?.let { styleStartLine(this, it) }
                attachSessionSatellite(s, this)
            }
            val selected = HashSet<Int>()
            val checkViews = LinkedHashMap<Int, CheckBox>()
            val legend = TextView(this).apply {
                setTextColor(0xFFA9C4BE.toInt())
                textSize = 12f
                setPadding(0, dp(6), 0, 0)
            }
            val highContrast = intArrayOf(
                0xFFFF3B30.toInt(), 0xFF2979FF.toInt(), 0xFFFFD60A.toInt(),
                0xFF34C759.toInt(), 0xFFFF2D95.toInt(), 0xFF32D4FF.toInt(),
                0xFFFF9F0A.toInt(), 0xFFAF52DE.toInt(),
            )
            fun colorMapFor(sel: Set<Int>): Map<Int, Int> {
                val order = sel.sorted()
                val pal = when (order.size) {
                    2 -> intArrayOf(0xFFFF3B30.toInt(), 0xFF2979FF.toInt())
                    3 -> intArrayOf(0xFFFF3B30.toInt(), 0xFFFFD60A.toInt(), 0xFF2979FF.toInt())
                    else -> highContrast
                }
                return order.mapIndexed { i, lap -> lap to pal[i % pal.size] }.toMap()
            }
            fun textOn(color: Int): Int {
                val r = Color.red(color) / 255.0
                val g = Color.green(color) / 255.0
                val b = Color.blue(color) / 255.0
                return if (0.299 * r + 0.587 * g + 0.114 * b > 0.62) 0xFF101010.toInt()
                else 0xFFFFFFFF.toInt()
            }
            fun updateChecks(colors: Map<Int, Int>) {
                for ((lap, cb) in checkViews) {
                    val on = selected.contains(lap)
                    val c = colors[lap] ?: 0xFF62727A.toInt()
                    val fill = if (on) (c and 0x00FFFFFF) or 0x66000000 else 0x332F3A40
                    cb.background = GradientDrawable().apply {
                        cornerRadius = dp(5).toFloat()
                        setColor(fill)
                        if (lap == best) setStroke(dp(2), 0xFF8B5CF6.toInt())
                    }
                    cb.setTextColor(if (on) textOn(c) else 0xFF8A9A9A.toInt())
                    cb.setTypeface(Typeface.DEFAULT, if (lap == best) Typeface.BOLD else Typeface.NORMAL)
                    cb.buttonTintList = ColorStateList.valueOf(
                        if (on) textOn(c) else 0xFF8A9A9A.toInt()
                    )
                    cb.setPadding(dp(8), dp(3), dp(8), dp(3))
                }
            }
            fun refreshMap() {
                map.setMarker(null)
                val colors = colorMapFor(selected)
                if (selected.size == 1) {
                    val lap = selected.first()
                    val data = traces[lap]
                    if (data != null) {
                        val seg = accelerationSegments(data)
                        val base = if (lap == best) 0xFFFFD700.toInt() else 0xFFE6F5F1.toInt()
                        map.setLayers(listOf(TrackMapView.Layer(data.points, base, "L$lap", seg)))
                        map.setMarker(maxSpeedMarker(data))
                        legend.text = if (data.speeds.isNotEmpty()) {
                            "L$lap 单选：绿=加速，红=减速，黄点=最高速 ${String.format(Locale.US, "%.0f", data.speeds.maxOrNull() ?: 0.0)} km/h"
                        } else {
                            "L$lap 单选：该圈没有速度数据"
                        }
                        updateChecks(colors)
                        return
                    }
                }
                map.setLayers(selected.sorted().mapNotNull { lap ->
                    val data = traces[lap] ?: return@mapNotNull null
                    TrackMapView.Layer(data.points, colors[lap] ?: 0xFF66E0D2.toInt(), "L$lap")
                })
                legend.text = "可勾选单圈或多圈叠加；单选时显示加减速颜色和最高速位置。"
                updateChecks(colors)
            }
            content.addView(map)
            val checks = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(0, dp(4), 0, dp(4))
            }
            for (lap in traces.keys.sorted()) {
                checks.addView(CheckBox(this).apply {
                    text = "L$lap"
                    textSize = 12f
                    isChecked = true
                    checkViews[lap] = this
                    setOnCheckedChangeListener { _, checked ->
                        if (checked) selected.add(lap) else selected.remove(lap)
                        refreshMap()
                    }
                })
            }
            content.addView(HorizontalScrollView(this).apply { addView(checks) })
            content.addView(legend)
            content.addView(meta("绿=加速  红=减速  黄点=最高速"))
            selected.addAll(traces.keys)
            refreshMap()
        }
        if (laps.isEmpty() && s.lapTimes.isEmpty()) {
            content.addView(meta("没有有效圈速。"))
        } else if (laps.isNotEmpty()) {
            for (l in laps) {
                val row = LinearLayout(this).apply {
                    orientation = LinearLayout.VERTICAL
                    setPadding(0, dp(6), 0, dp(6))
                }
                val isBest = l.lap == best
                row.addView(
                    TextView(this).apply {
                        text = "第 ${l.lap} 圈   ${formatLap(l.time)}" +
                            (if (isBest) "   BEST" else "") +
                            (if (l.deleted) "   (已删除)" else "")
                        setTextColor(
                            when {
                                l.deleted -> 0xFF8A9A9A.toInt()
                                isBest -> 0xFFFFD700.toInt()
                                else -> 0xFFF0F6F4.toInt()
                            }
                        )
                        textSize = 14f
                        setTypeface(typeface, if (isBest) Typeface.BOLD else Typeface.NORMAL)
                    }
                )
                val corrected = traces[l.lap]?.speeds.orEmpty()
                val avg = if (corrected.isNotEmpty()) corrected.average() else l.avgKmh
                val max = if (corrected.isNotEmpty()) corrected.maxOrNull() ?: l.maxKmh else l.maxKmh
                row.addView(
                    TextView(this).apply {
                        text = String.format(
                            Locale.US,
                            "距离 %.0fm  ·  均速 %.1f km/h  ·  最高 %.1f km/h  ·  %d 点",
                            l.distanceM, avg, max, l.samples,
                        )
                        setTextColor(0xFFA9C4BE.toInt())
                        textSize = 12f
                    }
                )
                content.addView(row)
            }
        } else {
            for ((index, t) in s.lapTimes.withIndex()) {
                val lap = index + 1
                val deleted = (s.deletedLapMask and (1 shl (lap - 1))) != 0
                content.addView(meta("第 $lap 圈   ${formatLap(t)}${if (deleted) "  (已删除)" else ""}"))
            }
        }
        val scroll = ScrollView(this).apply { addView(content) }
        return AlertDialog.Builder(this)
            .setTitle("Race Log 详情")
            .setView(scroll)
            .setPositiveButton("关闭", null)
            .create()
    }

    private fun editTrack(t: RaceTrack) {
        toast("编辑赛道已停用，请在设备端操作")
    }

    private fun satelliteWithOffset(
        t: RaceTrack,
        detail: TrackDetail,
        source: TrackSatellite,
        dxM: Float,
        dyM: Float,
        zoom: Float = 1f,
    ): TrackSatellite {
        val ns = detail.geoRef?.nscale?.toFloat() ?: return source
        if (ns <= 0f) return source
        val z = zoom.coerceIn(0.25f, 4f)
        val b = RectF(source.baseBounds)
        val cx = b.centerX()
        val cy = b.centerY()
        val halfW = b.width() * z / 2f
        val halfH = b.height() * z / 2f
        b.set(cx - halfW, cy - halfH, cx + halfW, cy + halfH)
        b.offset(dxM * ns, dyM * ns)
        return source.copy(
            bounds = b,
            baseBounds = RectF(source.baseBounds),
            alignDxM = dxM,
            alignDyM = dyM,
            alignZoom = z,
        )
    }

    private fun applySavedAlignment(
        t: RaceTrack,
        detail: TrackDetail,
        source: TrackSatellite,
    ): TrackSatellite {
        val uid = shareUid().ifBlank { "local" }
        val align = SatelliteAlignStore.get(this, t.uuid, t.id, uid)
        return satelliteWithOffset(t, detail, source, align.dxM, align.dyM, align.zoom)
    }

    private fun currentDeviceUid(): String = shareUid().ifBlank { "local" }

    private fun showTrackPreview(t: RaceTrack, detail: TrackDetail?) {
        if (detail == null) {
            toast("赛道轨迹尚未加载")
            return
        }
        val base = satelliteCache[t.id]
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), 0)
        }
        box.addView(meta(
            "卫星图叠加在轨迹上。用方向键微调本机显示；写入设备已停用，请在设备端调整。"
        ))
        val mapView = TrackMapView(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(300),
            ).apply { topMargin = dp(8) }
            setLayers(detail.points)
            styleStartLine(this, t, detail)
            base?.let { setSatellite(TrackMapView.Satellite(it.bitmap, it.bounds)) }
        }
        box.addView(mapView)
        if (base == null) {
            box.addView(meta("该赛道没有 GPS 基准，或卫星图加载失败。", warning = true))
            val dialog = AlertDialog.Builder(this)
                .setTitle("赛道卫星预览")
                .setView(ScrollView(this).apply { addView(box) })
                .setPositiveButton("关闭", null)
                .create()
            dialog.show()
            return
        }

        var dxM = base.alignDxM
        var dyM = base.alignDyM
        var zoom = base.alignZoom.coerceIn(0.25f, 4f)
        var current = satelliteWithOffset(t, detail, base, dxM, dyM, zoom)
        val offsetText = TextView(this).apply {
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 13f
            setPadding(0, dp(8), 0, 0)
        }
        fun refreshOffset() {
            current = satelliteWithOffset(t, detail, base, dxM, dyM, zoom)
            mapView.setSatellite(TrackMapView.Satellite(current.bitmap, current.bounds))
            offsetText.text = String.format(
                Locale.US,
                "偏移：左右 %+.1f m  ·  上下 %+.1f m  ·  缩放 %.0f%%",
                dxM, dyM, zoom * 100f,
            )
        }
        refreshOffset()
        box.addView(offsetText)
        box.addView(row(
            button("↑") { dyM += 1f; refreshOffset() },
            button("↓") { dyM -= 1f; refreshOffset() },
            button("←") { dxM -= 1f; refreshOffset() },
            button("→") { dxM += 1f; refreshOffset() },
        ))
        box.addView(row(
            button("上移 0.5m") { dyM += 0.5f; refreshOffset() },
            button("下移 0.5m") { dyM -= 0.5f; refreshOffset() },
            button("左移 0.5m") { dxM -= 0.5f; refreshOffset() },
            button("右移 0.5m") { dxM += 0.5f; refreshOffset() },
        ))
        box.addView(row(
            button("缩小") { zoom = (zoom - 0.1f).coerceAtLeast(0.25f); refreshOffset() },
            button("放大") { zoom = (zoom + 0.1f).coerceAtMost(4f); refreshOffset() },
            button("重置") { dxM = 0f; dyM = 0f; zoom = 1f; refreshOffset() },
        ))
        box.addView(meta(String.format(Locale.US, "卫星图覆盖 %.0f m；偏移/缩放仅保存用于本机显示。", base.spanM)))

        val dialog = AlertDialog.Builder(this)
            .setTitle("赛道卫星预览 / 手动对位")
            .setView(ScrollView(this).apply { addView(box) })
            .setNegativeButton("关闭", null)
            .setPositiveButton("保存本机显示", null)
            .create()
        dialog.setOnShowListener {
            val save = dialog.getButton(AlertDialog.BUTTON_POSITIVE)
            save.setOnClickListener {
                val uid = currentDeviceUid()
                SatelliteAlignStore.set(this, t.uuid, t.id, uid, SatelliteAlign(dxM, dyM, zoom))
                satelliteCache[t.id] = current
                dialog.dismiss()
                toast("卫星图偏移已保存（仅本机显示）")
                status("卫星图偏移已保存（仅本机显示）")
            }
        }
        dialog.show()
    }

    private fun syncTrackSatellite(t: RaceTrack, satellite: TrackSatellite?) {
        toast("同步卫星图到设备已停用，请在设备端操作")
    }

    private fun confirmDeleteTrack(t: RaceTrack) {
        toast("删除赛道已停用，请在设备端操作")
    }

    private fun deleteTrackLogs(trackSlot: Int, list: List<RaceSession>) {
        toast("清空 Race Log 已停用，请在设备端操作")
    }

    private fun confirmDeleteSession(s: RaceSession) {
        toast("删除 Race Log 已停用，请在设备端操作")
    }

    private fun exportSession(s: RaceSession) {
        if (!exportRunning.add(s.slot)) {
            toast("正在导出，请稍候…")
            return
        }
        val trackName = tracks.firstOrNull { it.id == s.trackSlot }?.name
            ?: s.trackName.ifBlank { "track-${s.trackSlot}" }
        val token = CloudStore.token(this)
        val uid = currentDeviceUid()
        val cache = sessionCsvCache[s.slot].orEmpty()
        if (token.isNullOrBlank() || uid.isBlank() || uid == "local") {
            if (cache.isNotBlank()) {
                status("正在生成离线缓存 CSV…")
                worker.execute {
                    writeExportAndShare(s, trackName, cache.toByteArray(Charsets.UTF_8), "离线缓存")
                }
            } else {
                exportRunning.remove(s.slot)
                fail("该场次没有可导出的 CSV（请登录云端账号后下载完整 CSV）")
                toast("该场次没有可导出的 CSV")
            }
            return
        }
        val sessionRef = s.uuid.ifBlank { s.slot.toString() }
        status("正在下载 CSV…")
        worker.execute {
            val result = runCatching { cloudApi.downloadSessionCsv(uid, sessionRef, token) }
            val bytes = result.getOrNull()
            if (bytes != null && bytes.isNotEmpty()) {
                writeExportAndShare(s, trackName, bytes, null)
                return@execute
            }
            if (cache.isNotBlank()) {
                writeExportAndShare(s, trackName, cache.toByteArray(Charsets.UTF_8), "离线缓存")
                return@execute
            }
            val e = result.exceptionOrNull()
            val msg = when {
                e == null -> "该场次没有可导出的 CSV"
                e.message?.contains("HTTP 404") == true -> "该场次没有可导出的 CSV"
                else -> "导出失败：${e.message}"
            }
            main.post {
                exportRunning.remove(s.slot)
                if (isFinishing) return@post
                fail(msg)
                toast(msg)
            }
        }
    }

    private fun writeExportAndShare(
        s: RaceSession,
        trackName: String,
        bytes: ByteArray,
        fallbackNote: String?,
    ) {
        val written = runCatching {
            val dir = File(cacheDir, "race_exports").apply { mkdirs() }
            val file = File(dir, RaceCsvExport.fileName(trackName, s.slot, s.uuid, s.id))
            file.writeBytes(bytes)
            file
        }
        main.post {
            exportRunning.remove(s.slot)
            if (isFinishing) return@post
            val file = written.getOrNull()
            if (file == null) {
                val msg = "导出失败：${written.exceptionOrNull()?.message ?: "写入 CSV 文件失败"}"
                fail(msg)
                toast(msg)
                return@post
            }
            val note = if (fallbackNote != null) "（$fallbackNote）" else ""
            status("已生成 ${file.name}$note")
            if (fallbackNote != null) toast("已导出离线缓存 CSV")
            runCatching {
                val uri = FileProvider.getUriForFile(this, "$packageName.files", file)
                val send = Intent(Intent.ACTION_SEND).apply {
                    type = "text/csv"
                    putExtra(Intent.EXTRA_STREAM, uri)
                    putExtra(Intent.EXTRA_SUBJECT, "RaceBrick session ${file.name}")
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }
                startActivity(Intent.createChooser(send, "导出 CSV 文件"))
            }.onFailure { e ->
                val msg = "导出失败：${e.message}"
                fail(msg)
                toast(msg)
            }
        }
    }

    private fun deletedLaps(s: RaceSession): String =
        (1..s.laps).filter { (s.deletedLapMask and (1 shl (it - 1))) != 0 }
            .joinToString("、")

    private fun card(): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setBackgroundResource(R.drawable.bg_card)
        setPadding(dp(12), dp(12), dp(12), dp(12))
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { bottomMargin = dp(10) }
    }

    private fun title(text: String): TextView = TextView(this).apply {
        this.text = text
        setTextColor(0xFFF0F6F4.toInt())
        textSize = 16f
        setTypeface(typeface, Typeface.BOLD)
    }

    private fun meta(text: String, warning: Boolean = false): TextView = TextView(this).apply {
        this.text = text
        setTextColor(if (warning) 0xFFE0A040.toInt() else 0xFFA9C4BE.toInt())
        textSize = 12f
        setPadding(0, dp(4), 0, 0)
    }

    private fun row(vararg children: Button): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        setPadding(0, dp(8), 0, 0)
        for (child in children) {
            addView(child)
        }
    }

    private fun button(text: String, danger: Boolean = false, action: () -> Unit): Button =
        Button(this).apply {
            this.text = text
            textSize = 12f
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(8), dp(6), dp(8), dp(6))
            setBackgroundResource(if (danger) R.drawable.btn_danger else R.drawable.btn_secondary)
            backgroundTintList = null
            setTextColor(if (danger) 0xFFFFDADA.toInt() else 0xFFD7E7E4.toInt())
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                .apply { marginStart = dp(4) }
            setOnClickListener { action() }
        }

    private fun empty(text: String) {
        llList.addView(TextView(this).apply {
            this.text = text
            setTextColor(0xFF6D817D.toInt())
            textSize = 13f
            setPadding(dp(4), dp(12), dp(4), dp(12))
        })
    }

    private fun status(text: String) {
        tvStatus.text = Lang.tr(text)
        tvStatus.setTextColor(0xFFA9C4BE.toInt())
    }

    private fun fail(text: String) {
        tvStatus.text = Lang.tr(text)
        tvStatus.setTextColor(0xFFFF9B9B.toInt())
    }

    private fun toast(text: String) {
        Toast.makeText(this, Lang.tr(text), Toast.LENGTH_SHORT).show()
    }

    private fun showBusy(title: String, message: String, progress: Boolean = false) {
        if (isFinishing) return
        hideBusy()
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(16), dp(20), dp(20))
        }
        busyText = TextView(this).apply {
            text = Lang.tr(message)
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 13f
        }
        box.addView(busyText)
        busyProgress = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = !progress
            max = 100
            this.progress = 0
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { topMargin = dp(12) }
        }
        box.addView(busyProgress)
        busyDialog = AlertDialog.Builder(this)
            .setTitle(Lang.tr(title))
            .setView(box)
            .setCancelable(false)
            .create()
            .also {
                it.setCanceledOnTouchOutside(false)
                it.show()
                Lang.localizeDialog(it)
            }
    }

    private fun updateBusy(progress: Int, message: String? = null) {
        busyProgress?.let {
            it.isIndeterminate = false
            it.progress = progress.coerceIn(0, 100)
        }
        if (message != null) busyText?.text = Lang.tr(message)
    }

    private fun hideBusy() {
        busyDialog?.dismiss()
        busyDialog = null
        busyProgress = null
        busyText = null
    }

    private fun confirm(title: String, message: String, action: () -> Unit) {
        val d = AlertDialog.Builder(this)
            .setTitle(Lang.tr(title))
            .setMessage(Lang.tr(message))
            .setNegativeButton(Lang.tr("取消"), null)
            .setPositiveButton(Lang.tr("确认")) { _, _ -> action() }
            .create()
        d.show()
        Lang.localizeDialog(d)
    }

    private fun offlineModeUi() {
        findViewById<Button>(R.id.btnRaceLoad).visibility = View.GONE
        findViewById<Button>(R.id.btnRaceCloud).visibility = View.GONE
        pbLoad.visibility = View.GONE
    }

    private fun loadCachedSnapshot() {
        val snap = LocalCache.loadSnapshot(this)
        trackDetailCache.clear()
        traceCache.clear()
        sessionLapCache.clear()
        logTraceCache.clear()
        sessionCsvCache.clear()
        satelliteCache.clear()
        if (snap == null) {
            tracks = emptyList()
            sessions = emptyList()
            logs = emptyList()
            perfRecords = emptyList()
            renderTracks()
            status("没有本地云端缓存；请登录并绑定设备 UID 后刷新云端数据")
            return
        }
        tracks = parseCacheTracks(snap)
        sessions = parseCacheSessions(snap)
        logs = parseCacheLogs(snap)
        perfRecords = emptyList()
        val sIn = snap.optJSONArray("sessions") ?: JSONArray()
        for (i in 0 until sIn.length()) {
            val o = sIn.optJSONObject(i) ?: continue
            val payload = o.optJSONObject("payload")
            val slot = o.optInt("local_slot", payload?.optInt("slot", -1) ?: -1)
            if (slot < 0) continue
            val csv = o.optString("csv", "")
            if (csv.isNotBlank()) sessionCsvCache[slot] = csv
            val laps = ArrayList<LapDetail>()
            val traces = LinkedHashMap<Int, TraceData>()
            val summary = o.optJSONObject("summary")
            val la = summary?.optJSONArray("laps")
            if (la != null) for (j in 0 until la.length()) {
                val l = la.optJSONObject(j) ?: continue
                val lap = l.optInt("lap")
                laps += LapDetail(
                    lap = lap, time = l.optDouble("time", 0.0),
                    samples = l.optLong("samples", 0), distanceM = l.optDouble("distance_m", 0.0),
                    avgKmh = l.optDouble("avg_kmh", 0.0), maxKmh = l.optDouble("max_kmh", 0.0),
                    deleted = false,
                )
                val pts = ArrayList<android.graphics.PointF>()
                val sp = ArrayList<Double>()
                val tm = ArrayList<Long>()
                val pa = l.optJSONArray("points")
                if (pa != null) for (k in 0 until pa.length()) {
                    val q = pa.optJSONArray(k) ?: continue
                    if (q.length() < 2) continue
                    pts += android.graphics.PointF(q.optDouble(0).toFloat(), q.optDouble(1).toFloat())
                    if (q.length() > 2) sp += q.optDouble(2, 0.0)
                    if (q.length() > 3) tm += (q.optDouble(3, 0.0) * 1000).toLong()
                }
                if (pts.size >= 2) traces[lap] = TraceData(pts, sp, tm)
            }
            if (traces.isEmpty() && csv.isNotBlank()) {
                val parsed = parseCsvTraces(csv)
                if (parsed.isNotEmpty()) traces.putAll(parsed)
            }
            if (laps.isEmpty()) {
                val s = sessions.firstOrNull { it.slot == slot }
                if (s != null) {
                    for ((idx, t) in s.lapTimes.withIndex()) {
                        laps += LapDetail(idx + 1, t, 0, 0.0, 0.0, 0.0, false)
                    }
                }
            }
            if (laps.isNotEmpty()) sessionLapCache[slot] = laps
            if (traces.isNotEmpty()) traceCache[slot] = traces
        }
        localMode = false
        val gen = ++generation
        when {
            showingLogs -> renderLogs()
            showingSessions -> renderSessions()
            showingPerfRecords -> renderPerfRecords()
            else -> renderTracks()
        }
        val uid = LocalCache.uid(this) ?: "未绑定"
        val version = LocalCache.dataVersion(this)
        val saved = LocalCache.savedAt(this)
        status(
            "${if (offlineMode) "离线缓存" else "云端数据（只读）"} · $uid · 版本 $version · 刷新 ${fmtCloudTime(saved)}" +
                " · ${tracks.size} 赛道 / ${sessions.size} Race Log"
        )
        if (!offlineMode) loadSatellites(gen, tracks, trackDetailCache, false, null)
    }

    private fun parseCacheTracks(snap: JSONObject): List<RaceTrack> {
        val out = ArrayList<RaceTrack>()
        val arr = snap.optJSONArray("tracks") ?: return out
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val p = o.optJSONObject("payload") ?: JSONObject()
            val id = o.optInt("local_id", p.optInt("id", -1))
            val points = localPoints(p)
            val detail = localDetail(p, points)
            if (detail != null) trackDetailCache[id] = detail
            out += RaceTrack(
                id = id,
                name = p.optString("name", o.optString("name", "")),
                geo = p.optBoolean("geo", detail?.geoRef != null),
                lengthM = p.optDouble("length_m", detail?.lengthM ?: 0.0),
                sections = p.optJSONArray("sections")?.length() ?: 0,
                widthM = p.optDouble("width", 5.0),
                startWidthM = p.optDouble("start_width", p.optDouble("width", 5.0)),
                startF = p.optDouble("start_f", 0.0),
                startOffsetM = p.optDouble("start_offset", 0.0),
                reverse = p.optBoolean("reverse", false),
                uuid = o.optString("track_uuid", "").ifBlank { p.optString("uuid", "") },
                revision = o.optInt("version", p.optInt("version", 1)),
                revisionId = o.optString("revision_id", "").ifBlank { p.optString("revision_id", "") },
            )
        }
        return out
    }

    private fun parseCacheSessions(snap: JSONObject): List<RaceSession> {
        val out = ArrayList<RaceSession>()
        val arr = snap.optJSONArray("sessions") ?: return out
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val p = o.optJSONObject("payload") ?: JSONObject()
            val times = ArrayList<Double>()
            p.optJSONArray("lap_times")?.let { a -> for (j in 0 until a.length()) times += a.optDouble(j, 0.0) }
            val lapIds = ArrayList<String>()
            p.optJSONArray("lap_ids")?.let { a -> for (j in 0 until a.length()) lapIds += a.optString(j, "") }
            out += RaceSession(
                slot = o.optInt("local_slot", p.optInt("slot", -1)),
                id = p.optLong("id", 0L),
                trackSlot = p.optInt("track", o.optInt("track_local_id", -1)),
                trackName = p.optString("track_name", o.optString("track_name", "")),
                startEpoch = p.optLong("start", o.optLong("start_epoch", 0L)),
                durationMs = p.optLong("duration_ms", o.optLong("duration_ms", 0L)),
                samples = p.optLong("samples", 0L),
                laps = p.optInt("laps", o.optInt("laps", times.size)),
                deletedLapMask = p.optInt("deleted_laps", 0),
                lapTimes = times,
                uuid = p.optString("session_uuid", o.optString("session_uuid", "")),
                trackUuid = p.optString("track_uuid", o.optString("track_uuid", "")),
                trackRevisionId = p.optString("track_revision_id", o.optString("track_revision_id", "")),
                trackVersion = p.optInt("track_version", o.optInt("track_version", 0)),
                endEpoch = p.optLong("end", o.optLong("end_epoch", 0L)),
                sampleSize = p.optInt("sample_size", o.optInt("sample_size", 16)),
                lapIds = lapIds,
                contentHash = p.optString("content_hash", o.optString("content_hash", "")),
            )
        }
        return out
    }

    private fun parseCacheLogs(snap: JSONObject): List<RaceLogEntry> {
        val out = ArrayList<RaceLogEntry>()
        val arr = snap.optJSONArray("logs") ?: return out
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val p = o.optJSONObject("payload") ?: JSONObject()
            val times = ArrayList<Double>()
            p.optJSONArray("lap_times")?.let { a -> for (j in 0 until a.length()) times += a.optDouble(j, 0.0) }
            val idx = o.optInt("local_index", p.optInt("index", -1))
            out += RaceLogEntry(
                index = idx, trackName = p.optString("track_name", o.optString("track_name", "")),
                date = p.optString("date", ""), mode = p.optInt("mode", 0),
                durationS = p.optDouble("duration", 0.0), laps = p.optInt("laps", o.optInt("laps", 0)),
                bestS = p.optDouble("best", 0.0), bestIndex = p.optInt("best_index", 0),
                hasBest = p.optInt("has_best", 0) != 0, vehicle = p.optInt("vehicle", 0),
                lapTimes = times,
            )
            val trace = ArrayList<android.graphics.PointF>()
            p.optJSONArray("trace")?.let { a ->
                if (a.length() > 0 && a.opt(0) is JSONArray) {
                    for (j in 0 until a.length()) {
                        val q = a.optJSONArray(j) ?: continue
                        if (q.length() >= 2) trace += android.graphics.PointF(
                            q.optDouble(0).toFloat(), q.optDouble(1).toFloat(),
                        )
                    }
                } else {
                    var j = 0
                    while (j + 1 < a.length()) {
                        trace += android.graphics.PointF(a.optDouble(j).toFloat(), a.optDouble(j + 1).toFloat())
                        j += 2
                    }
                }
            }
            if (idx >= 0) logTraceCache[idx] = trace
        }
        return out
    }

    private fun showCloudAccount() {
        startActivityForResult(Intent(this, CloudLoginActivity::class.java), REQUEST_CLOUD_LOGIN)
    }

    private fun fmtCloudTime(epoch: Long): String {
        if (epoch <= 0L) return "尚未同步"
        return SimpleDateFormat("MM-dd HH:mm", Locale.getDefault()).format(Date(epoch * 1000L))
    }

    private fun fmtCloudBytes(bytes: Long): String {
        if (bytes >= 1024L * 1024L) return String.format(Locale.US, "%.2f MB", bytes / 1024.0 / 1024.0)
        if (bytes >= 1024L) return String.format(Locale.US, "%.1f KB", bytes / 1024.0)
        return "$bytes B"
    }

    private fun formatTime(epoch: Long): String {
        if (epoch <= 1_600_000_000L) return "时间未同步"
        return SimpleDateFormat("MM-dd HH:mm:ss", Locale.getDefault()).format(Date(epoch * 1000L))
    }

    private fun formatDuration(ms: Long): String {
        val total = (ms / 1000L).coerceAtLeast(0L)
        return String.format(Locale.US, "%d:%02d", total / 60L, total % 60L)
    }

    private fun formatLap(seconds: Double): String {
        if (seconds <= 0.0) return "--"
        val total = seconds
        val m = (total / 60.0).toInt()
        val s = total - m * 60
        return String.format(Locale.US, "%d:%06.3f", m, s)
    }

    private fun formatLength(m: Double): String =
        if (m >= 1000.0) String.format(Locale.US, "%.2f km", m / 1000.0)
        else String.format(Locale.US, "%.0f m", m)

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    override fun onDestroy() {
        generation++
        hideBusy()
        worker.shutdownNow()
        satelliteWorker.shutdownNow()
        cloudWorker.shutdownNow()
        super.onDestroy()
    }
}
