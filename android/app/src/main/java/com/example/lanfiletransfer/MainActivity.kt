package com.example.lanfiletransfer

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.Bundle
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.ListView
import android.widget.ProgressBar
import android.widget.TextView
import org.json.JSONArray

class MainActivity : Activity() {
    private lateinit var localAddressText: TextView
    private lateinit var serviceStatusText: TextView
    private lateinit var statusText: TextView
    private lateinit var serviceButton: Button
    private lateinit var deviceList: ListView
    private lateinit var manualAddressEdit: EditText
    private lateinit var progressBar: ProgressBar
    private lateinit var sendButton: Button
    private lateinit var cancelSendButton: Button
    private lateinit var deviceAdapter: ArrayAdapter<String>
    private val devices = mutableListOf<PeerDevice>()
    private val pendingDialogs = mutableSetOf<Long>()
    private var serviceActive = false
    private var receiverRegistered = false
    private var selectedAddress: String? = null
    private var selectedPort = WINDOWS_TCP_PORT
    private var pendingFilePickerAddress: String? = null
    private var pendingFilePickerPort = WINDOWS_TCP_PORT

    private val serviceReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            when (intent.action) {
                TransferService.ACTION_STATUS -> {
                    serviceActive = intent.getBooleanExtra(TransferService.EXTRA_ACTIVE, false)
                    serviceStatusText.text = intent.getStringExtra(TransferService.EXTRA_MESSAGE)
                        ?: if (serviceActive) "接收服务运行中" else "接收服务未启动"
                    val message = intent.getStringExtra(TransferService.EXTRA_MESSAGE).orEmpty()
                    if (message.startsWith("发送完成：") || message.startsWith("发送失败：")) {
                        sendButton.isEnabled = true
                        cancelSendButton.isEnabled = false
                    }
                    when {
                        message.startsWith("接收完成：") -> {
                            progressBar.progress = 1000
                            statusText.text = message
                        }
                        message.startsWith("接收失败：") -> {
                            progressBar.progress = 0
                            statusText.text = message
                        }
                    }
                    updateServiceButton()
                }
                TransferService.ACTION_DEVICES -> showDevices(intent.getStringExtra(TransferService.EXTRA_DEVICES))
                TransferService.ACTION_OFFER -> {
                    if (hasWindowFocus()) showOffer(intent)
                }
                TransferService.ACTION_PROGRESS -> updateProgress(intent)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        localAddressText = findViewById(R.id.localAddressText)
        serviceStatusText = findViewById(R.id.serviceStatusText)
        statusText = findViewById(R.id.statusText)
        serviceButton = findViewById(R.id.serviceButton)
        deviceList = findViewById(R.id.deviceList)
        manualAddressEdit = findViewById(R.id.manualAddressEdit)
        progressBar = findViewById(R.id.transferProgress)
        sendButton = findViewById(R.id.sendButton)
        cancelSendButton = findViewById(R.id.cancelSendButton)
        deviceAdapter = ArrayAdapter(this, android.R.layout.simple_list_item_single_choice, mutableListOf())
        deviceList.adapter = deviceAdapter

        localAddressText.text = "本机 IPv4：${localIpv4Addresses().ifEmpty { "未检测到，请连接 Wi-Fi" }}"
        serviceButton.setOnClickListener {
            if (serviceActive) stopTransferService() else startTransferService()
        }
        deviceList.setOnItemClickListener { _, _, position, _ ->
            val device = devices.getOrNull(position) ?: return@setOnItemClickListener
            selectedAddress = device.address
            selectedPort = device.port
            manualAddressEdit.setText(device.address)
            statusText.text = "已选择：${device.name}（${device.address}:${device.port}）"
        }
        sendButton.setOnClickListener { selectFileToSend() }
        cancelSendButton.setOnClickListener {
            startService(Intent(this, TransferService::class.java).setAction(TransferService.ACTION_CANCEL_SEND))
            statusText.text = "正在取消发送…"
        }
        requestNotificationPermissionIfNeeded()
        updateServiceButton()
        handleOfferIntent(intent)
    }

    override fun onStart() {
        super.onStart()
        registerServiceReceiver()
    }

    override fun onResume() {
        super.onResume()
        localAddressText.text = "本机 IPv4：${localIpv4Addresses().ifEmpty { "未检测到，请连接 Wi-Fi" }}"
        handleOfferIntent(intent)
    }

    override fun onStop() {
        if (receiverRegistered) {
            unregisterReceiver(serviceReceiver)
            receiverRegistered = false
        }
        super.onStop()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleOfferIntent(intent)
    }

    @Suppress("DEPRECATION")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQUEST_OPEN_FILE || resultCode != RESULT_OK) return
        val uri = data?.data ?: return
        val address = pendingFilePickerAddress ?: return
        contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        progressBar.progress = 0
        statusText.text = "正在连接电脑并发送文件…"
        sendButton.isEnabled = false
        cancelSendButton.isEnabled = true
        val intent = Intent(this, TransferService::class.java)
            .setAction(TransferService.ACTION_SEND)
            .putExtra(TransferService.EXTRA_URI, uri.toString())
            .putExtra(TransferService.EXTRA_ADDRESS, address)
            .putExtra(TransferService.EXTRA_PORT, pendingFilePickerPort)
        startTransferServiceIntent(intent)
    }

    private fun registerServiceReceiver() {
        if (receiverRegistered) return
        val filter = IntentFilter().apply {
            addAction(TransferService.ACTION_STATUS)
            addAction(TransferService.ACTION_DEVICES)
            addAction(TransferService.ACTION_OFFER)
            addAction(TransferService.ACTION_PROGRESS)
        }
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(serviceReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            @Suppress("DEPRECATION")
            registerReceiver(serviceReceiver, filter)
        }
        receiverRegistered = true
    }

    private fun startTransferService() {
        val intent = Intent(this, TransferService::class.java)
        startTransferServiceIntent(intent)
        serviceActive = true
        serviceStatusText.text = "正在启动接收服务…"
        updateServiceButton()
    }

    private fun startTransferServiceIntent(intent: Intent) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) startForegroundService(intent)
        else startService(intent)
    }

    private fun stopTransferService() {
        stopService(Intent(this, TransferService::class.java))
        serviceActive = false
        serviceStatusText.text = "接收服务未启动"
        devices.clear()
        deviceAdapter.clear()
        selectedAddress = null
        updateServiceButton()
    }

    private fun updateServiceButton() {
        if (!::serviceButton.isInitialized) return
        serviceButton.text = if (serviceActive) "停止接收与设备发现" else "启动接收与设备发现"
    }

    private fun showDevices(jsonText: String?) {
        val json = runCatching { JSONArray(jsonText ?: "[]") }.getOrNull() ?: return
        val updated = mutableListOf<PeerDevice>()
        for (index in 0 until json.length()) {
            val item = json.optJSONObject(index) ?: continue
            val id = item.optString("deviceId")
            val name = item.optString("name")
            val address = item.optString("address")
            val port = item.optInt("tcpPort", -1)
            if (id.isBlank() || name.isBlank() || address.isBlank() || port !in 1..65535) continue
            updated += PeerDevice(id, name, address, port, item.optString("platform"))
        }
        val previousId = devices.firstOrNull { it.address == selectedAddress }?.id
        devices.clear()
        devices.addAll(updated)
        deviceAdapter.clear()
        deviceAdapter.addAll(updated.map { "${it.name} (${it.platform})\n${it.address}:${it.port}" })
        if (previousId != null) {
            val newIndex = devices.indexOfFirst { it.id == previousId }
            if (newIndex >= 0) deviceList.setItemChecked(newIndex, true)
        }
    }

    private fun selectFileToSend() {
        val manualIp = manualAddressEdit.text.toString().trim()
        val address = manualIp.ifBlank { selectedAddress.orEmpty() }
        if (address.isBlank()) {
            statusText.text = "请先选择在线电脑，或输入电脑 IPv4 地址。"
            return
        }
        if (!isIpv4Address(address)) {
            statusText.text = "请输入有效的电脑 IPv4 地址。"
            return
        }
        pendingFilePickerAddress = address
        pendingFilePickerPort = if (manualIp.isBlank()) selectedPort else WINDOWS_TCP_PORT
        val picker = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
        }
        @Suppress("DEPRECATION")
        startActivityForResult(picker, REQUEST_OPEN_FILE)
    }

    private fun handleOfferIntent(intent: Intent?) {
        if (intent?.hasExtra(TransferService.EXTRA_TRANSFER_ID) != true) return
        showOffer(intent)
        intent.removeExtra(TransferService.EXTRA_TRANSFER_ID)
    }

    private fun showOffer(intent: Intent) {
        val transferId = intent.getLongExtra(TransferService.EXTRA_TRANSFER_ID, -1L)
        if (transferId < 0 || !pendingDialogs.add(transferId)) return

        val address = intent.getStringExtra(TransferService.EXTRA_ADDRESS).orEmpty()
        val name = intent.getStringExtra(TransferService.EXTRA_NAME).orEmpty()
        val size = intent.getLongExtra(TransferService.EXTRA_SIZE, 0L)
        AlertDialog.Builder(this)
            .setTitle("收到文件")
            .setMessage("来自 $address 的文件：\n$name\n大小：${formatBytes(size)}\n\n是否接收？")
            .setPositiveButton("接收") { _, _ -> decideTransfer(transferId, true) }
            .setNegativeButton("拒绝") { _, _ -> decideTransfer(transferId, false) }
            .setOnCancelListener { decideTransfer(transferId, false) }
            .show()
    }

    private fun decideTransfer(id: Long, accept: Boolean) {
        pendingDialogs.remove(id)
        val intent = Intent(this, TransferService::class.java)
            .setAction(TransferService.ACTION_DECIDE)
            .putExtra(TransferService.EXTRA_TRANSFER_ID, id)
            .putExtra(TransferService.EXTRA_ACCEPT, accept)
        startService(intent)
        statusText.text = if (accept) "已确认接收，等待文件…" else "已拒绝文件。"
    }

    private fun updateProgress(intent: Intent) {
        val current = intent.getLongExtra(TransferService.EXTRA_CURRENT, 0L)
        val total = intent.getLongExtra(TransferService.EXTRA_SIZE, 0L)
        val name = intent.getStringExtra(TransferService.EXTRA_NAME).orEmpty()
        progressBar.progress = if (total <= 0) 0 else ((current * 1000L) / total).toInt().coerceIn(0, 1000)
        statusText.text = "传输中：$name（${formatBytes(current)} / ${formatBytes(total)}）"
    }

    private fun localIpv4Addresses(): String {
        return runCatching {
            val addresses = mutableListOf<String>()
            val interfaces = java.net.NetworkInterface.getNetworkInterfaces()
            while (interfaces.hasMoreElements()) {
                val networkInterface = interfaces.nextElement()
                if (!networkInterface.isUp || networkInterface.isLoopback) continue
                val inetAddresses = networkInterface.inetAddresses
                while (inetAddresses.hasMoreElements()) {
                    val address = inetAddresses.nextElement()
                    if (address is java.net.Inet4Address && !address.isLoopbackAddress) {
                        addresses += address.hostAddress ?: continue
                    }
                }
            }
            addresses.distinct().joinToString("、")
        }.getOrDefault("")
    }

    private fun isIpv4Address(value: String): Boolean {
        val parts = value.split('.')
        return parts.size == 4 && parts.all { part ->
            part.isNotEmpty() && part.all { character -> character.isDigit() } &&
                part.toIntOrNull()?.let { it in 0..255 } == true
        }
    }

    private fun requestNotificationPermissionIfNeeded() {
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
        }
    }

    companion object {
        private const val REQUEST_OPEN_FILE = 1
        private const val REQUEST_NOTIFICATIONS = 2
    }
}
