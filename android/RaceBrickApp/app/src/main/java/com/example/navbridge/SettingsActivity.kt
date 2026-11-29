package com.example.navbridge

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.Settings
import android.widget.Button
import android.widget.EditText
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity

class SettingsActivity : LocalizedActivity() {
    private lateinit var etKey: EditText
    private lateinit var etRaceUrl: EditText
    private lateinit var tvSign: TextView
    private lateinit var tvVersion: TextView
    private lateinit var tvMediaStatus: TextView
    private lateinit var tvLanguage: TextView
    private lateinit var tvSatelliteSource: TextView
    private lateinit var btnSatelliteSource: Button

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_settings)

        etKey = findViewById(R.id.etKey)
        etRaceUrl = findViewById(R.id.etRaceUrl)
        tvSign = findViewById(R.id.tvSign)
        tvVersion = findViewById(R.id.tvVersion)
        tvMediaStatus = findViewById(R.id.tvMediaStatus)
        tvLanguage = findViewById(R.id.tvLanguage)
        tvSatelliteSource = findViewById(R.id.tvSatelliteSource)
        btnSatelliteSource = findViewById(R.id.btnSatelliteSource)

        etKey.setText(Keys.amap(this))
        etRaceUrl.setText(RaceApi.baseUrl(this))
        tvSign.text = "包名：$packageName\nSHA1：${Keys.signSha1(this)}"
        tvVersion.text = "RaceBrick ${BuildConfig.VERSION_NAME} (${BuildConfig.VERSION_CODE})"

        findViewById<Button>(R.id.btnBack).setOnClickListener { finish() }

        fun refreshSatelliteSource() {
            val source = SatelliteSource.current(this)
            tvSatelliteSource.text = "当前：${source.label}"
            btnSatelliteSource.text = "切换为${source.other().label}"
        }
        refreshSatelliteSource()
        btnSatelliteSource.setOnClickListener {
            SatelliteSource.set(this, SatelliteSource.current(this).other())
            refreshSatelliteSource()
            Toast.makeText(this, "卫星图来源已切换，重新打开赛道列表后生效", Toast.LENGTH_SHORT).show()
        }

        val btnLanguage = findViewById<Button>(R.id.btnLanguage)
        fun refreshLanguage() {
            tvLanguage.text = if (Lang.isEnglish) "当前语言：英文" else "当前语言：中文"
            btnLanguage.text = "切换语言"
        }
        refreshLanguage()
        btnLanguage.setOnClickListener {
            Lang.setEnglish(this, !Lang.isEnglish)
            val i = Intent(this, HomeActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
            startActivity(i)
        }
        findViewById<Button>(R.id.btnSaveRaceUrl).setOnClickListener {
            val saved = RaceApi.saveBaseUrl(this, etRaceUrl.text.toString())
            etRaceUrl.setText(saved)
            Toast.makeText(this, Lang.tr("设备地址已保存：$saved"), Toast.LENGTH_SHORT).show()
        }
        findViewById<Button>(R.id.btnBackground).setOnClickListener {
            startActivity(Intent(
                Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                Uri.parse("package:$packageName"),
            ))
        }
        findViewById<Button>(R.id.btnSaveKey).setOnClickListener {
            val key = etKey.text.toString().trim()
            if (key.isEmpty()) {
                Toast.makeText(this, Lang.tr("Key 不能为空"), Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            if (!Keys.save(this, key)) {
                Toast.makeText(this, Lang.tr("保存失败"), Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            Toast.makeText(this, Lang.tr("已保存，正在重启"), Toast.LENGTH_SHORT).show()
            val i = Intent(this, HomeActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_NEW_TASK)
            startActivity(i)
            Runtime.getRuntime().exit(0)
        }
    }

    override fun onResume() {
        super.onResume()
        tvMediaStatus.text = if (MediaControl.hasAccess(this)) {
            "通知使用权：已授权（ESP 可控制音乐）"
        } else {
            "通知使用权：未授权（请在系统设置中开启）"
        }
        tvMediaStatus.setTextColor(
            if (MediaControl.hasAccess(this)) 0xFF5ED6A3.toInt() else 0xFFE0A040.toInt()
        )
    }
}
