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

class LibraryTracksActivity : AppCompatActivity() {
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
    private var tracks: List<LibraryTrack> = emptyList()
    private var deviceBase = ""
    private var deviceUid = ""

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        deviceBase = intent.getStringExtra(EXTRA_BASE) ?: RaceApi.baseUrl(this)
        deviceUid = intent.getStringExtra(EXTRA_UID) ?: LocalCache.uid(this).orEmpty()
        val token = CloudStore.token(this)
        if (token.isNullOrBlank()) {
            Toast.makeText(this, "请先登录云端", Toast.LENGTH_SHORT).show()
            finish()
            return
        }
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
            text = "我的云端赛道库"
            setTextColor(0xFF66E0D2.toInt())
            textSize = 22f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        header.addView(Button(this).apply {
            text = "公开赛道"
            setOnClickListener {
                startActivity(android.content.Intent(this@LibraryTracksActivity, PublicTracksActivity::class.java)
                    .putExtra(PublicTracksActivity.EXTRA_BASE, deviceBase)
                    .putExtra(PublicTracksActivity.EXTRA_UID, deviceUid))
            }
        })
        header.addView(Button(this).apply {
            text = "返回"
            setOnClickListener { finish() }
        })
        root.addView(header)
        status = TextView(this).apply {
            text = "正在读取云端赛道库…"
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(6), 0, dp(4))
        }
        root.addView(status)
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(list) }, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
        ))
        setContentView(root)
        load()
    }

    override fun onDestroy() {
        worker.shutdownNow()
        super.onDestroy()
    }

    private fun load() {
        val token = CloudStore.token(this) ?: return
        status.text = "正在读取云端赛道库…"
        worker.execute {
            runCatching { api.libraryTracks(token) }
                .onSuccess { rows -> main.post {
                    tracks = rows
                    list.removeAllViews()
                    if (rows.isEmpty()) {
                        status.text = "云端赛道库为空"
                        list.addView(TextView(this@LibraryTracksActivity).apply {
                            text = "请先在公开赛道或网站创建并保存赛道。"
                            setTextColor(0xFF8A9A9A.toInt())
                            setPadding(dp(4), dp(12), dp(4), dp(12))
                        })
                    } else {
                        status.text = "云端赛道 ${rows.size} 条"
                        for (t in rows) list.addView(card(t))
                    }
                } }
                .onFailure { e -> main.post {
                    status.text = "读取失败：${e.message}"
                } }
        }
    }

    private fun card(t: LibraryTrack): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setBackgroundColor(0xFF111923.toInt())
        setPadding(dp(14), dp(12), dp(14), dp(12))
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ).apply { topMargin = dp(8) }
        addView(TextView(this@LibraryTracksActivity).apply {
            text = t.name.ifBlank { "未命名赛道" } + if (t.isPublic) "  ·  公开" else "  ·  私有"
            setTextColor(0xFFF0F6F4.toInt())
            textSize = 16f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        })
        addView(TextView(this@LibraryTracksActivity).apply {
            text = String.format(Locale.US, "%.0f m  ·  %s  ·  %s  ·  更新 %s",
                t.payload.optDouble("length_m", 0.0),
                if (t.payload.optBoolean("geo", false)) "GPS" else "本地",
                if (t.source == "device") "设备" else "云端库",
                fmt(t.updatedAt))
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(4), 0, 0)
        })
        addView(Button(this@LibraryTracksActivity).apply {
            text = "详情 / 下载到 Local"
            setOnClickListener { openDetail(t) }
        })
    }

    private fun openDetail(t: LibraryTrack) {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), dp(8))
        }
        val points = pointsOf(t.payload)
        if (points.size >= 2) {
            val map = TrackMapView(this).apply {
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(260),
                )
                setLayers(listOf(TrackMapView.Layer(points, 0xFF66E0D2.toInt(), t.name)))
                startF = t.payload.optDouble("start_f", 0.0).toFloat()
                widthM = t.payload.optDouble("start_width", 10.0).toFloat()
                trackLengthM = t.payload.optDouble("length_m", 0.0).toFloat()
                startOffsetM = t.payload.optDouble("start_offset", 0.0).toFloat()
                reverse = t.payload.optBoolean("reverse", false)
            }
            box.addView(map)
            loadCloudSatellite(t.payload, map)
        }
        box.addView(TextView(this).apply {
            text = "${t.name.ifBlank { "未命名赛道" }}\n" +
                String.format(Locale.US, "长度 %.0f m  ·  %s  ·  %s",
                    t.payload.optDouble("length_m", 0.0),
                    if (t.payload.optBoolean("geo", false)) "GPS" else "本地",
                    if (t.isPublic) "公开" else "私有") +
                "\n赛道 UUID ${t.trackUuid}" +
                (t.publicId?.let { "\n公开 ID $it" } ?: "")
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(6), 0, 0)
        })
        box.addView(TextView(this).apply {
            text = "下载到 Local 后会保留赛道 UUID；重复下载不会创建副本。"
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(6), 0, 0)
        })
        if (deviceBase.isNotBlank()) {
            box.addView(Button(this).apply {
                text = "直接导入到 RaceBrick 设备"
                setOnClickListener { importToDevice(t, this) }
            })
        } else {
            box.addView(TextView(this).apply {
                text = "从 Race 页面连接设备后可直接导入。"
                setTextColor(0xFF6D817D.toInt())
                textSize = 11f
                setPadding(0, dp(6), 0, 0)
            })
        }
        val dialog = AlertDialog.Builder(this)
            .setTitle("云端赛道")
            .setView(ScrollView(this).apply { addView(box) })
            .setNegativeButton("取消", null)
            .setPositiveButton("下载到 Local", null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                worker.execute {
                    val result = db.importSharedTrack(t.payload)
                    main.post {
                        when (result.status) {
                            "imported" -> {
                                toast("已下载到 Local：${result.name}")
                                dialog.dismiss()
                            }
                            "exists" -> toast("Local 已有相同 UUID 的赛道，未覆盖")
                            else -> toast("赛道数据无效，无法下载")
                        }
                    }
                }
            }
        }
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun importToDevice(track: LibraryTrack, button: Button) {
        button.isEnabled = false
        button.text = "正在写入设备…"
        worker.execute {
            runCatching { DeviceTrackImporter.import(this, deviceBase, deviceUid, track.payload) }
                .onSuccess { result -> main.post {
                    runCatching { db.importSharedTrack(track.payload) }
                    button.text = if (result.updated) "已更新设备槽位 ${result.slot}" else "已导入设备槽位 ${result.slot}"
                    toast(if (result.updated) "已更新设备 Track：${result.name}（已加入 Local）" else "已导入设备：${result.name}（已加入 Local）")
                } }
                .onFailure { e -> main.post {
                    button.isEnabled = true
                    button.text = "直接导入到 RaceBrick 设备"
                    toast("导入设备失败：${e.message}")
                } }
        }
    }

    private fun loadCloudSatellite(payload: JSONObject, map: TrackMapView) {
        val detail = trackDetail(payload) ?: return
        worker.execute {
            val sat = runCatching {
                TrackSatelliteApi.load(detail, null, SatelliteSource.current(this@LibraryTracksActivity))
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

    private fun fmt(epoch: Long): String =
        if (epoch <= 0) "未知" else SimpleDateFormat("MM-dd HH:mm", Locale.getDefault())
            .format(Date(epoch * 1000L))

    private fun toast(text: String) {
        Toast.makeText(this, Lang.tr(text), Toast.LENGTH_SHORT).show()
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()
}
