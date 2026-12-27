package com.example.navbridge

import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

/**
 * Cloud-only status / pull page. Android reads the server snapshot into the
 * local offline cache; it never talks to the device over HTTP, never uploads
 * phone relay snapshots and never writes data back to the device.
 */
class SyncActivity : AppCompatActivity() {
    companion object {
        const val EXTRA_BASE = "base"
        const val EXTRA_UID = "uid"
        private const val REQUEST_CLOUD_LOGIN = 3101
    }

    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val db by lazy { SyncLocalDb(this) }
    private val cloud = CloudApi()
    private var uid: String = ""
    private var cloudStatus = "未登录"
    private var cloudCounts = "—"
    private var cloudDetail = ""
    private var lastError: String? = null
    private var busy: AlertDialog? = null
    private lateinit var content: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        uid = intent.getStringExtra(EXTRA_UID).orEmpty().trim()
        if (uid.isBlank()) uid = LocalCache.uid(this).orEmpty()
        if (uid.isBlank()) uid = runCatching { db.summary().uid }.getOrNull().orEmpty()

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
            text = Lang.tr("同步 · 云端只读")
            setTextColor(0xFF66E0D2.toInt())
            textSize = 22f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        header.addView(Button(this).apply {
            text = Lang.tr("返回")
            setOnClickListener { finish() }
        })
        root.addView(header)
        content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(content) }, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f
        ))
        setContentView(root)
        renderLocal()
        refresh()
    }

    private fun refresh() {
        renderLocal()
        val token = CloudStore.token(this)
        if (token == null) {
            cloudStatus = "未登录"
            cloudCounts = "—"
            cloudDetail = "登录后可绑定设备 UID 并拉取云端数据"
            renderLocal()
            return
        }
        if (uid.isBlank()) {
            cloudStatus = "未绑定设备 UID"
            cloudCounts = "—"
            cloudDetail = "请先在“账户 / 绑定设备 UID”中绑定"
            renderLocal()
            return
        }
        cloudStatus = "正在读取云端状态…"
        renderLocal()
        worker.execute {
            var cs: String
            var cc: String
            var detail: String
            try {
                val st = cloud.state(uid, token)
                cs = "在线 · 版本 ${st.dataVersion}"
                cc = "${st.tracks} tracks · ${st.sessions} sessions · ${st.logs} logs"
                detail = "revision ${st.revision} · 最近拉取 ${date(CloudStore.lastSyncAt(this, uid))}"
                lastError = null
            } catch (e: Exception) {
                cs = if (LocalCache.hasCache(this)) "离线 · 使用本地缓存" else "错误"
                cc = "—"
                detail = e.message ?: "读取失败"
                lastError = e.message
            }
            main.post {
                cloudStatus = cs
                cloudCounts = cc
                cloudDetail = detail
                renderLocal()
            }
        }
    }

    private fun renderLocal() {
        if (!::content.isInitialized) return
        content.removeAllViews()
        val cache = LocalCache.summary(this)
        content.addView(panel("CLOUD（服务器）", cloudStatus, cloudCounts, cloudDetail))
        content.addView(connector("cloud -> local cache：只读拉取，不上传、不写设备"))
        if (cache != null) {
            content.addView(panel(
                "LOCAL CACHE（离线只读）",
                "设备 UID：${cache.uid}",
                "${cache.tracks} tracks · ${cache.sessions} sessions · ${cache.logs} logs",
                "云端版本 ${cache.dataVersion} · 缓存时间 ${date(cache.savedAt)}",
            ))
        } else {
            content.addView(panel(
                "LOCAL CACHE（离线只读）",
                if (uid.isBlank()) "尚未绑定设备 UID" else "尚无云端缓存",
                "—",
                "登录并绑定设备 UID 后，点击“刷新云端数据”即可缓存离线查看",
            ))
        }
        lastError?.let {
            content.addView(TextView(this).apply {
                text = "云端读取提示：$it"
                setTextColor(0xFFE0A040.toInt())
                textSize = 12f
                setPadding(0, dp(8), 0, 0)
            })
        }
        content.addView(TextView(this).apply {
            text = "说明：设备数据由 RaceBrick 设备直接上传服务器；手机端只拉取服务器数据。" +
                "手机不再执行设备 HTTP 数据同步、手机中继上传、写回设备 Track 或本地/云端冲突上传。"
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(8), 0, dp(6))
        })
        val logged = CloudStore.token(this) != null
        content.addView(button(if (logged) "账户 / 绑定设备 UID（${CloudStore.username(this)}）" else "登录云端账号") {
            loginDialog()
        })
        content.addView(button("绑定设备 UID") { bindDialog() })
        content.addView(button("刷新云端数据（只读拉取）") { pullCloud() })
        content.addView(button("进入 RACE 查看云端 Tracks / Race Log") {
            startActivity(Intent(this, RaceActivity::class.java)
                .putExtra(RaceActivity.EXTRA_OFFLINE, false))
        })
        content.addView(button("云端赛道库 / 公开赛道") {
            startActivity(Intent(this, LibraryTracksActivity::class.java)
                .putExtra(LibraryTracksActivity.EXTRA_UID, uid))
        })
        content.addView(button("公开与 RAW 授权（服务器端）") {
            val token = CloudStore.token(this)
            if (token.isNullOrBlank()) {
                toast("请先登录云端")
                loginDialog()
            } else if (uid.isBlank()) {
                toast("请先绑定设备 UID")
                bindDialog()
            } else {
                startActivity(Intent(this, SharingActivity::class.java)
                    .putExtra(SharingActivity.EXTRA_UID, uid))
            }
        })
        content.addView(button("云端历史记录（只读加载到缓存）") { cloudHistory() })
    }

    private fun panel(title: String, status: String, counts: String, detail: String): LinearLayout {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(0xFF111923.toInt())
            setPadding(dp(14), dp(12), dp(14), dp(12))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(8) }
        }
        box.addView(TextView(this).apply {
            text = title
            setTextColor(0xFF66E0D2.toInt())
            textSize = 16f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
        })
        box.addView(label(status, 0xFFF0F6F4.toInt()))
        box.addView(label(counts, 0xFFA9C4BE.toInt()))
        if (detail.isNotBlank()) box.addView(label(detail, 0xFF7F93A5.toInt()))
        return box
    }

    private fun connector(text: String): TextView = label("  ↕  $text", 0xFF8FA2B5.toInt()).apply {
        textSize = 11f
        setPadding(dp(8), dp(5), 0, dp(5))
    }

    private fun label(text: String, color: Int): TextView = TextView(this).apply {
        this.text = text
        setTextColor(color)
        textSize = 13f
        setPadding(0, dp(3), 0, 0)
    }

    private fun button(text: String, action: () -> Unit): Button = Button(this).apply {
        this.text = Lang.tr(text)
        textSize = 12f
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(8) }
        setOnClickListener { action() }
    }

    private fun bindDialog() {
        if (busy != null) return
        if (CloudStore.token(this).isNullOrBlank()) {
            toast("请先登录云端")
            loginDialog()
            return
        }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(8), dp(18), dp(4))
        }
        val input = EditText(this).apply {
            hint = "设备 UID，例如 esp32s3-774ED0"
            setSingleLine(true)
            setText(uid)
            setSelection(text.length)
        }
        box.addView(input)
        box.addView(TextView(this).apply {
            text = "绑定复用账号 UID 绑定（POST /api/platform/bind）。绑定后可拉取设备直传服务器的 Track / Race Log。"
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(6), 0, 0)
        })
        val dialog = AlertDialog.Builder(this)
            .setTitle(Lang.tr("绑定设备 UID"))
            .setView(box)
            .setNegativeButton(Lang.tr("取消"), null)
            .setPositiveButton(Lang.tr("绑定"), null)
            .create()
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val target = input.text.toString().trim()
                if (target.isBlank()) {
                    toast("请输入设备 UID")
                    return@setOnClickListener
                }
                val token = CloudStore.token(this)
                if (token == null) return@setOnClickListener
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).isEnabled = false
                worker.execute {
                    runCatching {
                        cloud.bind(target, token)
                        LocalCache.selectUid(this, target)
                        val pull = runCatching { CloudSyncManager.pull(this, target, token) }.getOrNull()
                        pull
                    }.onSuccess { pull ->
                        main.post {
                            dialog.dismiss()
                            uid = target
                            if (pull != null) {
                                toast("UID 已绑定，云端已刷新：${pull.tracks} 赛道 / ${pull.sessions} Race Log")
                            } else {
                                toast("UID 已绑定；云端拉取稍后重试")
                            }
                            refresh()
                        }
                    }.onFailure { e ->
                        main.post {
                            dialog.getButton(AlertDialog.BUTTON_POSITIVE).isEnabled = true
                            toast("绑定失败：${e.message}")
                        }
                    }
                }
            }
        }
        dialog.show()
        Lang.localizeDialog(dialog)
    }

    private fun pullCloud() {
        if (busy != null) return
        val token = CloudStore.token(this)
        if (token.isNullOrBlank()) {
            toast("请先登录云端")
            loginDialog()
            return
        }
        if (uid.isBlank()) {
            toast("请先绑定设备 UID")
            bindDialog()
            return
        }
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(12), dp(20), dp(16))
        }
        val msg = TextView(this).apply { text = "正在刷新云端数据…"; setTextColor(0xFFA9C4BE.toInt()) }
        box.addView(msg)
        box.addView(ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = true
        })
        busy = AlertDialog.Builder(this).setTitle(Lang.tr("云端只读拉取")).setView(box)
            .setCancelable(false).create().also { it.show() }
        worker.execute {
            runCatching {
                CloudSyncManager.pull(this, uid, token) { m, _ -> main.post { msg.text = m } }
            }.onSuccess { r ->
                main.post {
                    busy?.dismiss()
                    busy = null
                    cloudStatus = "在线 · 版本 ${r.dataVersion}"
                    cloudCounts = "${r.tracks} tracks · ${r.sessions} sessions · ${r.logs} logs"
                    cloudDetail = "revision ${r.revision} · 最近拉取 ${date(r.fetchedAt)}"
                    lastError = null
                    toast("云端数据已刷新（只读缓存）：${r.tracks} 赛道 / ${r.sessions} Race Log")
                    renderLocal()
                }
            }.onFailure { e ->
                main.post {
                    busy?.dismiss()
                    busy = null
                    lastError = e.message
                    toast("云端刷新失败：${e.message}")
                    renderLocal()
                }
            }
        }
    }

    private fun cloudHistory() {
        if (busy != null) return
        val token = CloudStore.token(this)
        if (token.isNullOrBlank()) {
            toast("请先登录云端")
            loginDialog()
            return
        }
        if (uid.isBlank()) {
            toast("请先绑定设备 UID")
            bindDialog()
            return
        }
        worker.execute {
            try {
                val arr = CloudApi().history(uid, token)
                main.post {
                    if (arr.length() == 0) {
                        toast("没有云端历史记录")
                        return@post
                    }
                    val labels = ArrayList<String>()
                    for (i in 0 until arr.length()) {
                        val o = arr.optJSONObject(i) ?: continue
                        val ts = o.optLong("created_at", 0L)
                        val d = if (ts > 0) SimpleDateFormat("MM-dd HH:mm", Locale.getDefault())
                            .format(Date(ts * 1000L)) else "?"
                        labels += "$d · ${o.optInt("track_count")}T / ${o.optInt("session_count")}S / ${o.optInt("log_count")}L"
                    }
                    val d = AlertDialog.Builder(this)
                        .setTitle(Lang.tr("云端历史记录（只读）"))
                        .setItems(labels.toTypedArray()) { _, which ->
                            val o = arr.optJSONObject(which) ?: return@setItems
                            loadHistorySnapshot(uid, token, o.optInt("id", 0), labels[which])
                        }
                        .setNegativeButton(Lang.tr("关闭"), null)
                        .create()
                    d.show()
                    Lang.localizeDialog(d)
                }
            } catch (e: Exception) {
                main.post { toast("读取历史失败：${e.message}") }
            }
        }
    }

    private fun loadHistorySnapshot(uidNow: String, token: String, id: Int, label: String) {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(12), dp(20), dp(16))
        }
        box.addView(TextView(this).apply {
            text = "正在读取历史快照并保存到本地缓存…"
            setTextColor(0xFFA9C4BE.toInt())
        })
        box.addView(ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = true
        })
        busy = AlertDialog.Builder(this).setTitle(Lang.tr("云端历史（只读）")).setView(box)
            .setCancelable(false).create().also { it.show() }
        worker.execute {
            runCatching {
                val detail = CloudApi().historyDetail(uidNow, id, token)
                val snap = detail.optJSONObject("snapshot") ?: throw IllegalStateException("snapshot missing")
                LocalCache.saveCloudSnapshot(this, uidNow, snap, snap.optInt("data_version", 0))
                snap
            }.onSuccess {
                main.post {
                    busy?.dismiss()
                    busy = null
                    toast("历史快照已加载到本地缓存：$label")
                    refresh()
                }
            }.onFailure { e ->
                main.post {
                    busy?.dismiss()
                    busy = null
                    toast("历史快照读取失败：${e.message}")
                }
            }
        }
    }

    private fun loginDialog() {
        startActivityForResult(
            Intent(this, CloudLoginActivity::class.java),
            REQUEST_CLOUD_LOGIN,
        )
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQUEST_CLOUD_LOGIN && resultCode == RESULT_OK) {
            uid = LocalCache.uid(this).orEmpty().ifBlank { uid }
            toast("已登录 ${CloudStore.username(this)}")
            refresh()
        }
    }

    private fun date(ts: Long): String =
        if (ts <= 0) "—" else SimpleDateFormat("MM-dd HH:mm", Locale.getDefault())
            .format(Date(ts * 1000L))

    private fun toast(s: String) = Toast.makeText(this, Lang.tr(s), Toast.LENGTH_SHORT).show()
    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    override fun onDestroy() {
        worker.shutdownNow()
        busy?.dismiss()
        super.onDestroy()
    }
}
