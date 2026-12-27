package com.example.navbridge

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.Gravity
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import java.util.concurrent.Executors

class CloudLoginActivity : AppCompatActivity() {
    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private val api = CloudApi()
    private var busy = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(0xFF06090C.toInt())
            setPadding(dp(18), dp(34), dp(18), dp(18))
        }
        val top = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        top.addView(TextView(this).apply {
            text = "RaceBrick 账户"
            setTextColor(0xFFF2B95C.toInt())
            textSize = 22f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        top.addView(Button(this).apply {
            text = "返回"
            setOnClickListener { finish() }
        })
        root.addView(top)
        root.addView(TextView(this).apply {
            text = "使用与 racebrick.tfworks.cn 相同的 RaceBrick Cloud 账号。设备数据由设备直接上传到服务器，手机端只拉取云端数据并缓存离线查看。"
            setTextColor(0xFF8FA2B5.toInt())
            textSize = 12f
            setPadding(0, dp(8), 0, dp(16))
        })

        if (!CloudStore.token(this).isNullOrBlank()) {
            showLoggedIn(root)
            setContentView(ScrollView(this).apply { addView(root) })
            return
        }

        val user = EditText(this).apply {
            hint = "用户名"
            setSingleLine(true)
            setTextColor(0xFFF0F6F4.toInt())
            setHintTextColor(0xFF6D817D.toInt())
        }
        val pass = EditText(this).apply {
            hint = "密码"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            setSingleLine(true)
            setTextColor(0xFFF0F6F4.toInt())
            setHintTextColor(0xFF6D817D.toInt())
        }
        val status = TextView(this).apply {
            text = ""
            setTextColor(0xFFE0A040.toInt())
            setTextSize(12f)
            setPadding(0, dp(10), 0, 0)
        }
        val login = button("登录") { auth(false, user, pass, status) }
        val register = button("注册新账户") { auth(true, user, pass, status) }
        root.addView(user, matchWrap())
        root.addView(pass, matchWrap())
        root.addView(login, matchWrap().apply { topMargin = dp(10) })
        root.addView(register, matchWrap().apply { topMargin = dp(8) })
        root.addView(status, matchWrap())
        setContentView(ScrollView(this).apply { addView(root) })
    }

    private fun showLoggedIn(root: LinearLayout) {
        val token = CloudStore.token(this).orEmpty()
        val user = CloudStore.username(this)
        root.addView(TextView(this).apply {
            text = "已登录：$user"
            setTextColor(0xFF66E0D2.toInt())
            textSize = 18f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setPadding(0, dp(6), 0, dp(12))
        })
        root.addView(TextView(this).apply {
            text = "公开圈速榜的车手名将使用这个账户名；绑定设备 UID 后可拉取该设备的云端 Track / Race Log。"
            setTextColor(0xFF8FA2B5.toInt())
            textSize = 12f
        })

        val currentUid = LocalCache.uid(this) ?: runCatching {
            val db = SyncLocalDb(this)
            try { db.summary().uid } finally { db.close() }
        }.getOrNull() ?: ""
        root.addView(TextView(this).apply {
            text = "绑定设备 UID（复用账号 UID 绑定）"
            setTextColor(0xFFF0F6F4.toInt())
            textSize = 14f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setPadding(0, dp(16), 0, dp(4))
        })
        val uidInput = EditText(this).apply {
            hint = "设备 UID，例如 esp32s3-774ED0"
            setSingleLine(true)
            setText(currentUid)
            setSelection(text.length)
            setTextColor(0xFFF0F6F4.toInt())
            setHintTextColor(0xFF6D817D.toInt())
        }
        root.addView(uidInput, matchWrap().apply { topMargin = dp(4) })
        val status = TextView(this).apply {
            text = if (currentUid.isBlank()) "尚未绑定设备 UID" else "当前设备 UID：$currentUid"
            setTextColor(0xFFA9C4BE.toInt())
            textSize = 12f
            setPadding(0, dp(8), 0, 0)
        }
        root.addView(status, matchWrap())
        root.addView(button("绑定设备 UID") {
            bindDevice(uidInput.text.toString().trim(), status)
        }, matchWrap().apply { topMargin = dp(10) })
        root.addView(button("刷新云端数据（只读）") {
            refreshCloud(uidInput.text.toString().trim(), status)
        }, matchWrap().apply { topMargin = dp(8) })
        root.addView(TextView(this).apply {
            text = "绑定后设备上传的 Track / Race Log 会出现在手机端的云端数据里；手机不会连接设备 HTTP 或上传本地数据。也可先在网页绑定后直接刷新。"
            setTextColor(0xFF6D817D.toInt())
            textSize = 11f
            setPadding(0, dp(8), 0, 0)
        })

        root.addView(button("切换账号") {
            CloudStore.clear(this)
            recreate()
        }, matchWrap().apply { topMargin = dp(18) })
        root.addView(button("退出登录") {
            CloudStore.clear(this)
            toast("已退出登录")
            recreate()
        }, matchWrap().apply { topMargin = dp(8) })
        root.addView(button("关闭") { finish() }, matchWrap().apply { topMargin = dp(8) })
    }

    private fun bindDevice(uid: String, status: TextView) {
        if (busy) return
        if (uid.isBlank()) {
            status.text = "请输入设备 UID"
            return
        }
        val token = CloudStore.token(this) ?: return
        busy = true
        status.text = "正在绑定设备 UID：$uid…"
        worker.execute {
            runCatching {
                val result = api.bind(uid, token)
                LocalCache.selectUid(this, uid)
                val pull = runCatching { CloudSyncManager.pull(this, uid, token) }.getOrNull()
                result to pull
            }.onSuccess { (result, pull) ->
                main.post {
                    busy = false
                    val note = if (pull != null) {
                        "已绑定并对齐云端：版本 ${pull.dataVersion} · ${pull.tracks} 赛道 / ${pull.sessions} Race Log"
                    } else {
                        "已绑定设备 UID（云端拉取稍后重试）"
                    }
                    status.text = note
                    toast(if (result.optBoolean("created", false)) "已绑定新设备 UID" else "设备 UID 已绑定")
                    setResult(RESULT_OK)
                }
            }.onFailure { e ->
                main.post {
                    busy = false
                    status.text = "绑定失败：${e.message}"
                }
            }
        }
    }

    private fun refreshCloud(uid: String, status: TextView) {
        if (busy) return
        if (uid.isBlank()) {
            status.text = "请先填写设备 UID"
            return
        }
        val token = CloudStore.token(this) ?: return
        busy = true
        status.text = "正在刷新云端数据…"
        worker.execute {
            runCatching {
                LocalCache.selectUid(this, uid)
                CloudSyncManager.pull(this, uid, token)
            }.onSuccess { r ->
                main.post {
                    busy = false
                    status.text = "云端已刷新：版本 ${r.dataVersion} · ${r.tracks} 赛道 / ${r.sessions} Race Log"
                    setResult(RESULT_OK)
                }
            }.onFailure { e ->
                main.post {
                    busy = false
                    status.text = "刷新失败：${e.message}"
                }
            }
        }
    }

    private fun auth(register: Boolean, user: EditText, pass: EditText, status: TextView) {
        if (busy) return
        val username = user.text.toString().trim()
        val password = pass.text.toString()
        if (username.isBlank() || password.isBlank()) {
            status.text = "请输入用户名和密码"
            return
        }
        busy = true
        status.text = if (register) "正在注册…" else "正在登录…"
        worker.execute {
            runCatching {
                if (register) api.register(username, password) else api.login(username, password)
            }.onSuccess { account ->
                CloudStore.save(this, account.token, account.username)
                main.post {
                    busy = false
                    toast(if (register) "账户已创建，请绑定设备 UID" else "登录成功，请绑定设备 UID")
                    setResult(RESULT_OK)
                    recreate()
                }
            }.onFailure { e ->
                main.post {
                    busy = false
                    status.text = "操作失败：${e.message}"
                }
            }
        }
    }

    private fun button(text: String, action: () -> Unit): Button = Button(this).apply {
        this.text = text
        setTextColor(0xFFF2FFFB.toInt())
        setOnClickListener { action() }
    }

    private fun matchWrap(): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)

    private fun toast(text: String) = Toast.makeText(this, Lang.tr(text), Toast.LENGTH_SHORT).show()
    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    override fun onDestroy() {
        worker.shutdownNow()
        super.onDestroy()
    }
}
