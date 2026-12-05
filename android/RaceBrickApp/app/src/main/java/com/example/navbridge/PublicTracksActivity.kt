package com.example.navbridge

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import org.json.JSONArray
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

class PublicTracksActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_BASE = "base"
        const val EXTRA_UID = "uid"
    }

    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val api = CloudApi()
    private val db by lazy { SyncLocalDb(this) }
    private lateinit var list: LinearLayout
    private lateinit var status: TextView
    private lateinit var more: Button
    private var nextCursor: String? = null
    private var loading = false
    private var imported = false
    private var deviceBase = ""
    private var deviceUid = ""

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        deviceBase = intent.getStringExtra(EXTRA_BASE) ?: RaceApi.baseUrl(this)
        deviceUid = intent.getStringExtra(EXTRA_UID) ?: LocalCache.uid(this).orEmpty()
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(0xFF080C11.toInt())
            setPadding(dp(16), dp(24), dp(16), dp(16))
        }
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        header.addView(TextView(this).apply {
            text = "公开赛道"
            setTextColor(0xFF66E0D2.toInt())
            textSize = 22f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        header.addView(Button(this).apply {
            text = "我的云端库"
            setOnClickListener {
                startActivity(android.content.Intent(this@PublicTracksActivity, LibraryTracksActivity::class.java)
                    .putExtra(LibraryTracksActivity.EXTRA_BASE, deviceBase)
                    .putExtra(LibraryTracksActivity.EXTRA_UID, deviceUid))
            }
        })
        header.addView(Button(this).apply {
            text = "返回"
            setOnClickListener { finish() }
        })
        root.addView(header)
        status = TextView(this).apply {
            text = "正在读取公开赛道…"
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(6), 0, dp(4))
        }
        root.addView(status)
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(list) }, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
        ))
        more = Button(this).apply {
            text = "加载更多"
            visibility = android.view.View.GONE
            setOnClickListener { load(nextCursor, append = true) }
        }
        root.addView(more)
        setContentView(root)
        load(null, append = false)
    }

    override fun finish() {
        if (imported) setResult(RESULT_OK)
        super.finish()
    }

    override fun onDestroy() {
        worker.shutdownNow()
        super.onDestroy()
    }

    private fun load(cursor: String?, append: Boolean) {
        if (loading) return
        loading = true
        status.text = "正在读取公开赛道…"
        worker.execute {
            runCatching { api.publicTracks(20, cursor) }
                .onSuccess { page ->
                    main.post {
                        loading = false
                        if (!append) list.removeAllViews()
                        nextCursor = page.nextCursor
                        more.visibility = if (nextCursor != null) android.view.View.VISIBLE else android.view.View.GONE
                        if (page.tracks.isEmpty() && !append) {
                            status.text = "没有公开赛道"
                        } else {
                            status.text = "公开赛道 ${if (append) "已加载更多" else "${page.tracks.size} 条"}"
                            for (t in page.tracks) list.addView(card(t))
                        }
                        if (page.tracks.isEmpty() && !append) {
                            list.addView(TextView(this).apply {
                                text = "暂时没有公开赛道。"
                                setTextColor(0xFF8A9A9A.toInt())
                                setPadding(dp(4), dp(12), dp(4), dp(12))
                            })
                        }
                    }
                }
                .onFailure { e ->
                    main.post {
                        loading = false
                        status.text = "读取失败：${e.message}"
                    }
                }
        }
    }

    private fun card(t: PublicTrackSummary): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setBackgroundColor(0xFF111923.toInt())
        setPadding(dp(14), dp(12), dp(14), dp(12))
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { topMargin = dp(8) }
        addView(TextView(this@PublicTracksActivity).apply {
            text = t.name.ifBlank { "未命名赛道" }
            setTextColor(0xFFF0F6F4.toInt())
            textSize = 16f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        })
        addView(TextView(this@PublicTracksActivity).apply {
            text = String.format(Locale.US, "%.0f m  ·  %s", t.lengthM, if (t.geo) "GPS" else "本地")
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(4), 0, 0)
        })
        addView(TextView(this@PublicTracksActivity).apply {
            text = "更新 ${fmt(t.updatedAt)}"
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(2), 0, 0)
        })
        addView(Button(this@PublicTracksActivity).apply {
            text = "详情 / 下载"
            setOnClickListener { openDetail(t) }
        })
    }

    private fun openDetail(summary: PublicTrackSummary) {
        worker.execute {
            runCatching {
                val track = api.publicTrack(summary.publicId)
                val board = runCatching { api.publicLeaderboard(summary.publicId) }.getOrNull()
                val raws = runCatching { api.publicRawSessions(summary.publicId) }.getOrDefault(emptyList())
                Triple(track, board, raws)
            }
                .onSuccess { (track, board, raws) -> main.post { showDetail(track, board, raws) } }
                .onFailure { e -> main.post { toast("读取详情失败：${e.message}") } }
        }
    }

    private fun showDetail(
        track: PublicTrack,
        board: PublicLeaderboardPage?,
        raws: List<PublicRawSession>,
    ) {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), dp(8))
        }
        val points = pointsOf(track.payload)
        if (points.size >= 2) {
            val map = TrackMapView(this).apply {
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(260),
                )
                setLayers(listOf(TrackMapView.Layer(points, 0xFF66E0D2.toInt(), track.name)))
                startF = track.payload.optDouble("start_f", 0.0).toFloat()
                widthM = track.payload.optDouble("start_width", 10.0).toFloat()
                trackLengthM = track.payload.optDouble("length_m", 0.0).toFloat()
                startOffsetM = track.payload.optDouble("start_offset", 0.0).toFloat()
                reverse = track.payload.optBoolean("reverse", false)
            }
            box.addView(map)
            loadCloudSatellite(track.payload, map)
        }
        box.addView(TextView(this).apply {
            text = "${track.name.ifBlank { "未命名赛道" }}\n" +
                String.format(Locale.US, "长度 %.0f m  ·  %s  ·  公开 ID %s",
                    track.payload.optDouble("length_m", 0.0),
                    if (track.payload.optBoolean("geo", false)) "GPS" else "本地",
                    track.publicId)
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(6), 0, 0)
        })
        box.addView(TextView(this).apply {
            text = "导入 Local 或保存到云端库都会保留公开赛道 UUID；重复下载不会创建副本。"
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(6), 0, 0)
        })
        if (deviceBase.isNotBlank()) {
            box.addView(Button(this).apply {
                text = "导入到 RaceBrick 设备"
                setOnClickListener { importToDevice(track, this) }
            })
        } else {
            box.addView(TextView(this).apply {
                text = "从 Race 页面连接设备后可直接导入 Track。"
                setTextColor(0xFF6D817D.toInt())
                textSize = 11f
                setPadding(0, dp(6), 0, 0)
            })
        }
        box.addView(TextView(this).apply {
            text = "圈速榜单"
            setTextColor(0xFF66E0D2.toInt())
            textSize = 14f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setPadding(0, dp(10), 0, dp(2))
        })
        if (board == null) {
            box.addView(TextView(this).apply {
                text = "榜单读取失败"
                setTextColor(0xFFE0A040.toInt())
                textSize = 12f
            })
        } else if (board.entries.isEmpty()) {
            box.addView(TextView(this).apply {
                text = "暂无公开圈速"
                setTextColor(0xFF8A9A9A.toInt())
                textSize = 12f
            })
        } else {
            for (e in board.entries) {
                val row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = android.view.Gravity.CENTER_VERTICAL
                    setPadding(0, dp(3), 0, 0)
                }
                if (e.vehicle >= 0) row.addView(vehicleBadge(e.vehicle))
                row.addView(TextView(this).apply {
                    text = "P${e.rank}  ${e.driver}  ·  ${vehicleLabel(e.vehicle)}  ·  L${e.lapNumber}  ${formatLapMs(e.lapTimeMs)}"
                    setTextColor(0xFFE8F3F0.toInt())
                    textSize = 12f
                })
                box.addView(row)
            }
        }
        box.addView(TextView(this).apply {
            text = "RAW 轨迹（作者授权后可下载）"
            setTextColor(0xFF66E0D2.toInt())
            textSize = 14f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setPadding(0, dp(10), 0, dp(2))
        })
        if (raws.isEmpty()) {
            box.addView(TextView(this).apply {
                text = "没有已授权的 RAW"
                setTextColor(0xFF8A9A9A.toInt())
                textSize = 12f
            })
        } else {
            for (r in raws) {
                val row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = android.view.Gravity.CENTER_VERTICAL
                    setPadding(0, dp(4), 0, 0)
                }
                if (r.vehicle >= 0) row.addView(vehicleBadge(r.vehicle))
                row.addView(TextView(this).apply {
                    text = "${r.driver}  ·  ${vehicleLabel(r.vehicle)}  ·  L${r.lapCount}  ${formatLapMs(r.bestTime?.times(1000)?.toLong() ?: 0L)}"
                    setTextColor(0xFFE8F3F0.toInt())
                    textSize = 12f
                    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                })
                row.addView(Button(this).apply {
                    text = "下载 RAW"
                    textSize = 11f
                    setOnClickListener { downloadRaw(track.publicId, r) }
                })
                box.addView(row)
            }
        }
        val dialog = AlertDialog.Builder(this)
            .setTitle("公开赛道")
            .setView(ScrollView(this).apply { addView(box) })
            .setNegativeButton("取消", null)
            .setNeutralButton("存云端库", null)
            .setPositiveButton("导入 Local", null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                worker.execute {
                    val result = db.importSharedTrack(track.payload)
                    main.post {
                        when (result.status) {
                            "imported" -> {
                                imported = true
                                toast("已导入：${result.name}")
                                dialog.dismiss()
                            }
                            "exists" -> toast("本地已有相同 UUID 的赛道，未覆盖")
                            else -> toast("赛道数据无效，无法导入")
                        }
                    }
                }
            }
            val cloudButton = dialog.getButton(AlertDialog.BUTTON_NEUTRAL)
            cloudButton.setOnClickListener {
                val token = CloudStore.token(this)
                if (token.isNullOrBlank()) {
                    toast("请先登录云端")
                    return@setOnClickListener
                }
                cloudButton.isEnabled = false
                cloudButton.text = "保存中…"
                worker.execute {
                    runCatching { api.importPublicToLibrary(track.publicId, token) }
                        .onSuccess { result -> main.post {
                            cloudButton.isEnabled = true
                            cloudButton.text = if (result.exists) "已在云端库" else "已存云端库"
                            toast(if (result.exists) "该赛道已在你的云端库" else "已保存到云端赛道库")
                        } }
                        .onFailure { e -> main.post {
                            cloudButton.isEnabled = true
                            cloudButton.text = "存云端库"
                            toast("保存失败：${e.message}")
                        } }
                }
            }
        }
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun importToDevice(track: PublicTrack, button: Button) {
        button.isEnabled = false
        button.text = "正在写入设备…"
        worker.execute {
            runCatching { DeviceTrackImporter.import(this, deviceBase, deviceUid, track.payload) }
                .onSuccess { result -> main.post {
                    imported = true
                    runCatching { db.importSharedTrack(track.payload) }
                    button.text = if (result.updated) "已更新设备槽位 ${result.slot}" else "已导入设备槽位 ${result.slot}"
                    toast(if (result.updated) "已更新设备 Track：${result.name}（已加入 Local）" else "已导入设备：${result.name}（已加入 Local）")
                } }
                .onFailure { e -> main.post {
                    button.isEnabled = true
                    button.text = "导入到 RaceBrick 设备"
                    toast("导入设备失败：${e.message}")
                } }
        }
    }


    private fun downloadRaw(trackPublicId: String, raw: PublicRawSession) {
        val token = CloudStore.token(this)
        if (token.isNullOrBlank()) {
            toast("请先登录云端")
            return
        }
        Toast.makeText(this, "正在下载 RAW…", Toast.LENGTH_SHORT).show()
        worker.execute {
            runCatching {
                val bytes = api.downloadPublicRaw(trackPublicId, raw.sessionPublicId, token)
                val dir = java.io.File(filesDir, "shared_raw").apply { mkdirs() }
                val file = java.io.File(dir, "${trackPublicId}_${raw.sessionPublicId}.csv")
                file.writeBytes(bytes)
                file
            }.onSuccess { file ->
                main.post {
                    toast("RAW 已保存：${file.name}")
                }
            }.onFailure { e ->
                main.post { toast("RAW 下载失败：${e.message}") }
            }
        }
    }

    private fun vehicleLogoRes(value: Int): Int = when (value and 0x0F) {
        0 -> R.drawable.vehicle_0
        1 -> R.drawable.vehicle_1
        2 -> R.drawable.vehicle_2
        3 -> R.drawable.vehicle_3
        4 -> R.drawable.vehicle_4
        else -> R.drawable.vehicle_5
    }

    private fun vehicleLabel(value: Int): String = when (value and 0x0F) {
        0 -> "200cc"
        1 -> "SUPER 4T"
        2 -> "2T RACE"
        3 -> "RACE"
        4 -> "MOTO"
        5 -> "BIKE"
        else -> "车型未知"
    }

    private fun vehicleBadge(value: Int): android.widget.ImageView =
        android.widget.ImageView(this).apply {
            setImageResource(vehicleLogoRes(value))
            scaleType = android.widget.ImageView.ScaleType.FIT_CENTER
            layoutParams = LinearLayout.LayoutParams(dp(24), dp(24)).apply {
                marginEnd = dp(6)
            }
        }

    private fun loadCloudSatellite(payload: JSONObject, map: TrackMapView) {
        val detail = trackDetail(payload) ?: return
        worker.execute {
            val sat = runCatching {
                TrackSatelliteApi.load(detail, null, SatelliteSource.current(this@PublicTracksActivity))
            }.getOrNull() ?: return@execute
            main.post { map.setSatellite(TrackMapView.Satellite(sat.bitmap, sat.bounds)) }
        }
    }

    private fun trackDetail(payload: JSONObject): TrackDetail? {
        val points = pointsOf(payload)
        if (points.size < 2) return null
        val nscale = payload.optDouble("nscale", 0.0)
        val geoRef = if (payload.optBoolean("geo", false) && nscale > 1e-9) TrackGeoRef(
            lat0 = payload.optDouble("glat0", 0.0),
            lon0 = payload.optDouble("glon0", 0.0),
            nscale = nscale,
            nox = payload.optDouble("nox", 0.0),
            noy = payload.optDouble("noy", 0.0),
        ) else null
        val sections = ArrayList<Double>()
        payload.optJSONArray("sections")?.let { a ->
            for (i in 0 until a.length()) sections += a.optDouble(i, 0.0)
        }
        return TrackDetail(
            name = payload.optString("name", ""),
            lengthM = payload.optDouble("length_m", 0.0),
            widthM = payload.optDouble("width", 5.0),
            startWidthM = payload.optDouble("start_width", 10.0),
            startF = payload.optDouble("start_f", 0.0),
            startOffsetM = payload.optDouble("start_offset", 0.0),
            reverse = payload.optBoolean("reverse", false),
            points = listOf(TrackMapView.Layer(points, 0xFF66E0D2.toInt())),
            geoRef = geoRef,
            sections = sections,
        )
    }

    private fun pointsOf(payload: JSONObject): List<android.graphics.PointF> {
        val arr = payload.optJSONArray("points") ?: return emptyList()
        val out = ArrayList<android.graphics.PointF>()
        if (arr.length() > 0 && arr.opt(0) is JSONArray) {
            for (i in 0 until arr.length()) {
                val p = arr.optJSONArray(i) ?: continue
                if (p.length() >= 2) out += android.graphics.PointF(
                    p.optDouble(0).toFloat(), p.optDouble(1).toFloat(),
                )
            }
        } else {
            var i = 0
            while (i + 1 < arr.length()) {
                out += android.graphics.PointF(
                    arr.optDouble(i).toFloat(), arr.optDouble(i + 1).toFloat(),
                )
                i += 2
            }
        }
        return out
    }

    private fun formatLapMs(ms: Long): String {
        val total = ms.coerceAtLeast(0L)
        val m = total / 60000
        val s = (total % 60000) / 1000
        val millis = total % 1000
        return String.format(Locale.US, "%d:%02d.%03d", m, s, millis)
    }

    private fun fmt(epoch: Long): String =
        if (epoch <= 0) "未知" else SimpleDateFormat("MM-dd HH:mm", Locale.getDefault())
            .format(Date(epoch * 1000L))

    private fun toast(text: String) {
        Toast.makeText(this, Lang.tr(text), Toast.LENGTH_SHORT).show()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()
}
