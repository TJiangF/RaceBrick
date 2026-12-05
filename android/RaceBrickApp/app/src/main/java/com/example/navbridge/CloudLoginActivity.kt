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
            text = "使用与 racebrick.tfworks.cn 相同的 RaceBrick Cloud 账号。登录后公开赛道会显示你的用户名。"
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
        val user = CloudStore.username(this)
        root.addView(TextView(this).apply {
            text = "已登录：$user"
            setTextColor(0xFF66E0D2.toInt())
            textSize = 18f
            setTypeface(typeface, android.graphics.Typeface.BOLD)
            setPadding(0, dp(6), 0, dp(12))
        })
        root.addView(TextView(this).apply {
            text = "公开圈速榜的车手名将使用这个账户名。"
            setTextColor(0xFF8FA2B5.toInt())
            textSize = 12f
        })
        root.addView(button("切换账号") {
            CloudStore.clear(this)
            recreate()
        }, matchWrap().apply { topMargin = dp(16) })
        root.addView(button("退出登录") {
            CloudStore.clear(this)
            toast("已退出登录")
            recreate()
        }, matchWrap().apply { topMargin = dp(8) })
        root.addView(button("关闭") { finish() }, matchWrap().apply { topMargin = dp(8) })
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
                    toast(if (register) "账户已创建" else "登录成功：${account.username}")
                    setResult(RESULT_OK)
                    finish()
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
