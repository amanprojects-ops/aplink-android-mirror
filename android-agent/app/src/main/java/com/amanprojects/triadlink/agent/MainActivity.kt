package com.amanprojects.triadlink.agent

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.widget.Button
import android.widget.EditText
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat

class MainActivity : AppCompatActivity() {

    private lateinit var txtStatus: TextView
    private lateinit var edtPrimaryUrl: EditText
    private lateinit var edtFallbackUrl: EditText

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) {
        refreshStatus()
    }

    private val screenCaptureLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode == Activity.RESULT_OK && result.data != null) {
            val intent = Intent(this, TriadAgentService::class.java).apply {
                action = TriadAgentService.ACTION_START_STREAM
                putExtra(TriadAgentService.EXTRA_PROJECTION_CODE, result.resultCode)
                putExtra(TriadAgentService.EXTRA_PROJECTION_DATA, result.data)
            }
            startAgentForeground(intent)
            Toast.makeText(this, "Screen capture stream enabled!", Toast.LENGTH_SHORT).show()
        } else {
            Toast.makeText(this, "Screen capture permission denied.", Toast.LENGTH_SHORT).show()
        }
        refreshStatus()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        txtStatus = findViewById(R.id.txtStatus)
        edtPrimaryUrl = findViewById(R.id.edtPrimaryUrl)
        edtFallbackUrl = findViewById(R.id.edtFallbackUrl)

        edtPrimaryUrl.setText(AgentConfig.getPrimaryUrl(this))
        edtFallbackUrl.setText(AgentConfig.getFallbackUrl(this))

        requestRuntimePermissionsIfNeeded()

        findViewById<Button>(R.id.btnSaveConfig).setOnClickListener {
            AgentConfig.saveUrls(this, edtPrimaryUrl.text.toString(), edtFallbackUrl.text.toString())
            Toast.makeText(this, "Endpoints saved", Toast.LENGTH_SHORT).show()
            if (TriadAgentService.isRunning) {
                startAgentForeground(Intent(this, TriadAgentService::class.java).apply {
                    action = TriadAgentService.ACTION_RECONNECT
                })
            }
            refreshStatus()
        }

        findViewById<Button>(R.id.btnBattery).setOnClickListener {
            requestIgnoreBatteryOptimizations()
        }

        findViewById<Button>(R.id.btnAccessibility).setOnClickListener {
            startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))
        }

        findViewById<Button>(R.id.btnScreenCapture).setOnClickListener {
            val mgr = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
            screenCaptureLauncher.launch(mgr.createScreenCaptureIntent())
        }

        findViewById<Button>(R.id.btnStartAgent).setOnClickListener {
            AgentConfig.saveUrls(this, edtPrimaryUrl.text.toString(), edtFallbackUrl.text.toString())
            startAgentForeground(Intent(this, TriadAgentService::class.java).apply {
                action = TriadAgentService.ACTION_START
            })
            refreshStatus()
        }

        findViewById<Button>(R.id.btnStopAgent).setOnClickListener {
            startService(Intent(this, TriadAgentService::class.java).apply {
                action = TriadAgentService.ACTION_STOP
            })
            txtStatus.text = "Status: Service stop requested"
        }
    }

    override fun onResume() {
        super.onResume()
        refreshStatus()
    }

    private fun startAgentForeground(intent: Intent) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            ContextCompat.startForegroundService(this, intent)
        } else {
            startService(intent)
        }
    }

    @SuppressLint("BatteryLife")
    private fun requestIgnoreBatteryOptimizations() {
        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        if (!pm.isIgnoringBatteryOptimizations(packageName)) {
            val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS).apply {
                data = Uri.parse("package:$packageName")
            }
            startActivity(intent)
        } else {
            Toast.makeText(this, "Already exempt from battery optimization.", Toast.LENGTH_SHORT).show()
        }
    }

    private fun requestRuntimePermissionsIfNeeded() {
        val needed = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            needed.add(Manifest.permission.POST_NOTIFICATIONS)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            if (ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
                needed.add(Manifest.permission.BLUETOOTH_CONNECT)
            }
            if (ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_SCAN) != PackageManager.PERMISSION_GRANTED) {
                needed.add(Manifest.permission.BLUETOOTH_SCAN)
            }
        }
        if (needed.isNotEmpty()) {
            permissionLauncher.launch(needed.toTypedArray())
        }
    }

    private fun refreshStatus() {
        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        val batteryExempt = pm.isIgnoringBatteryOptimizations(packageName)
        val accEnabled = TriadAccessibilityService.isEnabled()
        val id = AgentConfig.getDeviceId(this)
        txtStatus.text = buildString {
            append("Device ID: $id\n")
            append("Service: ${if (TriadAgentService.isRunning) TriadAgentService.connectionState else "Stopped"}\n")
            append("Battery Exemption: ${if (batteryExempt) "OK" else "Needed"}  |  ")
            append("Accessibility: ${if (accEnabled) "OK" else "Needed"}")
        }
    }
}
