package com.example.lanfiletransfer

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.IBinder
import android.provider.OpenableColumns
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.NetworkInterface
import java.net.ServerSocket
import java.net.Socket
import java.net.InetSocketAddress
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import org.json.JSONArray
import org.json.JSONObject

class TransferService : Service() {
    private val running = AtomicBoolean(false)
    private val workers = Executors.newCachedThreadPool()
    private val peers = ConcurrentHashMap<String, SeenPeer>()
    private val pendingTransfers = ConcurrentHashMap<Long, PendingTransfer>()
    private val activeSockets = ConcurrentHashMap.newKeySet<Socket>()
    @Volatile private var serverSocket: ServerSocket? = null
    @Volatile private var discoverySocket: DatagramSocket? = null
    @Volatile private var outboundSocket: Socket? = null
    @Volatile private var deviceId: String = ""
    private var nextTransferId = 1L
    private val notificationManager by lazy {
        getSystemService(NotificationManager::class.java)
    }

    override fun onCreate() {
        super.onCreate()
        createNotificationChannel()
        deviceId = getSharedPreferences(PREFERENCES, MODE_PRIVATE)
            .getString(KEY_DEVICE_ID, null)
            ?: UUID.randomUUID().toString().also {
                getSharedPreferences(PREFERENCES, MODE_PRIVATE).edit()
                    .putString(KEY_DEVICE_ID, it).apply()
            }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                stopSelf()
                return START_NOT_STICKY
            }
            ACTION_CANCEL_SEND -> {
                outboundSocket?.close()
                return START_NOT_STICKY
            }
            ACTION_DECIDE -> {
                decideTransfer(
                    intent.getLongExtra(EXTRA_TRANSFER_ID, -1L),
                    intent.getBooleanExtra(EXTRA_ACCEPT, false)
                )
                return START_NOT_STICKY
            }
            ACTION_SEND -> {
                if (!running.get()) startReceiving()
                val uri = intent.getStringExtra(EXTRA_URI)
                val address = intent.getStringExtra(EXTRA_ADDRESS)
                val port = intent.getIntExtra(EXTRA_PORT, WINDOWS_TCP_PORT)
                if (uri != null && address != null) {
                    workers.execute { sendFile(Uri.parse(uri), address, port) }
                }
                return START_NOT_STICKY
            }
        }

        startReceiving()
        return START_NOT_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        broadcastStatus(false, "接收服务已停止")
        running.set(false)
        serverSocket?.close()
        discoverySocket?.close()
        outboundSocket?.close()
        activeSockets.forEach { runCatching { it.close() } }
        pendingTransfers.values.forEach {
            it.accepted = false
            it.decision.countDown()
            runCatching { it.socket.close() }
        }
        pendingTransfers.clear()
        workers.shutdownNow()
        notificationManager.cancelAll()
        super.onDestroy()
    }

    private fun startReceiving() {
        if (!running.compareAndSet(false, true)) return

        startForeground(NOTIFICATION_SERVICE, serviceNotification())
        broadcastStatus(true, "接收服务运行中：TCP $ANDROID_TCP_PORT，设备发现 UDP $DISCOVERY_PORT")
        workers.execute { runServer() }
        workers.execute { runDiscovery() }
    }

    private fun runServer() {
        try {
            ServerSocket().use { server ->
                server.reuseAddress = true
                server.bind(InetSocketAddress(InetAddress.getByName("0.0.0.0"), ANDROID_TCP_PORT))
                serverSocket = server
                server.soTimeout = 1000
                broadcastStatus(true, "手机接收端已监听 IPv4 TCP $ANDROID_TCP_PORT")
                while (running.get()) {
                    try {
                        val socket = server.accept()
                        socket.soTimeout = 120_000
                        activeSockets.add(socket)
                        broadcastStatus(
                            true,
                            "电脑已连接：${socket.inetAddress.hostAddress}，等待文件请求"
                        )
                        workers.execute { handleIncoming(socket) }
                    } catch (_: java.net.SocketTimeoutException) {
                        // Periodically check whether the service is stopping.
                    }
                }
            }
        } catch (error: IOException) {
            if (running.get()) {
                broadcastStatus(false, "启动手机接收端口失败：${error.message}")
                running.set(false)
                discoverySocket?.close()
                stopSelf()
            }
        } finally {
            serverSocket = null
        }
    }

    private fun handleIncoming(socket: Socket) {
        var transferId = -1L
        try {
            val input = BufferedInputStream(socket.getInputStream())
            val output = BufferedOutputStream(socket.getOutputStream())
            val header = JSONObject(String(readProtocolLine(input), Charsets.UTF_8))
            val name = header.optString("name")
            val size = header.optLong("size", -1L)
            if (header.optString("type") != "offer" || !safeFileName(name) ||
                size < 0 || size > MAX_FILE_SIZE
            ) {
                writeJson(output, JSONObject().put("type", "reject").put("reason", "文件信息无效或超过 2 GiB"))
                socket.close()
                return
            }

            transferId = synchronized(this) { nextTransferId++ }
            val pending = PendingTransfer(transferId, socket, name, size, socket.inetAddress.hostAddress ?: "")
            pendingTransfers[transferId] = pending
            showIncomingNotification(pending)
            broadcastOffer(pending)

            if (!pending.decision.await(2, TimeUnit.MINUTES)) {
                pending.accepted = false
            }
            pendingTransfers.remove(transferId)
            notificationManager.cancel(notificationId(transferId))

            if (pending.accepted != true) {
                writeJson(output, JSONObject().put("type", "reject").put("reason", "用户拒绝或确认超时"))
                socket.close()
                return
            }

            val directory = getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS)
                ?: File(filesDir, "Downloads")
            if (!directory.exists() && !directory.mkdirs()) {
                writeJson(output, JSONObject().put("type", "reject").put("reason", "无法创建接收目录"))
                socket.close()
                return
            }
            if (directory.usableSpace < size) {
                writeJson(output, JSONObject().put("type", "reject").put("reason", "存储空间不足"))
                socket.close()
                return
            }
            val temporary = File(directory, ".incoming-$transferId.part")
            val finalFile = reserveDestination(directory, name)
            try {
                writeJson(output, JSONObject().put("type", "accept"))
                temporary.outputStream().buffered().use { fileOutput ->
                    val buffer = ByteArray(64 * 1024)
                    var received = 0L
                    while (received < size) {
                        if (!running.get()) throw IOException("接收服务已停止")
                        val count = input.read(buffer, 0, minOf(buffer.size.toLong(), size - received).toInt())
                        if (count < 0) throw IOException("连接中断，文件未接收完整")
                        fileOutput.write(buffer, 0, count)
                        received += count
                        broadcastProgress(transferId, received, size, name)
                    }
                    fileOutput.flush()
                }
                if (!temporary.renameTo(finalFile)) throw IOException("无法保存接收文件")
            } catch (error: Exception) {
                temporary.delete()
                if (finalFile.exists() && finalFile.length() == 0L) finalFile.delete()
                throw error
            }

            writeJson(output, JSONObject().put("type", "done"))
            socket.close()
            broadcastStatus(true, "接收完成：${finalFile.absolutePath}")
            updateServiceNotification("接收完成：$name")
        } catch (error: Exception) {
            if (transferId >= 0) pendingTransfers.remove(transferId)
            runCatching { socket.close() }
            broadcastStatus(running.get(), "接收失败：${error.message ?: "未知错误"}")
        } finally {
            activeSockets.remove(socket)
            runCatching { socket.close() }
        }
    }

    private fun decideTransfer(id: Long, accept: Boolean) {
        val pending = pendingTransfers[id] ?: return
        if (pending.decision.count > 0) {
            pending.accepted = accept
            pending.decision.countDown()
        }
    }

    private fun runDiscovery() {
        var socket: DatagramSocket? = null
        try {
            socket = DatagramSocket(null).apply {
                reuseAddress = true
                broadcast = true
                bind(java.net.InetSocketAddress(DISCOVERY_PORT))
                soTimeout = 1000
            }
            discoverySocket = socket
            val buffer = ByteArray(4096)
            var lastAnnouncement = 0L
            while (running.get()) {
                val now = System.currentTimeMillis()
                if (now - lastAnnouncement >= ANNOUNCEMENT_INTERVAL_MS) {
                    announce(socket)
                    lastAnnouncement = now
                }

                try {
                    val packet = DatagramPacket(buffer, buffer.size)
                    socket.receive(packet)
                    val json = JSONObject(String(packet.data, packet.offset, packet.length, Charsets.UTF_8))
                    val id = json.optString("deviceId")
                    val name = json.optString("name")
                    val port = json.optInt("tcpPort", -1)
                    if (json.optString("type") == "announce" &&
                        json.optInt("protocol", -1) == 1 &&
                        id.isNotBlank() && id != deviceId && name.isNotBlank() &&
                        port in 1..65535
                    ) {
                        val device = PeerDevice(
                            id,
                            name,
                            packet.address.hostAddress ?: continue,
                            port,
                            json.optString("platform")
                        )
                        val previous = peers.put(id, SeenPeer(device, now))
                        if (previous?.device != device) broadcastDevices()
                    }
                } catch (_: java.net.SocketTimeoutException) {
                    // Timeout is used to send periodic announcements and expire peers.
                } catch (_: Exception) {
                    // Ignore malformed or unrelated UDP packets.
                }

                val expiry = System.currentTimeMillis() - DEVICE_EXPIRY_MS
                val removed = peers.entries.removeIf { it.value.lastSeen < expiry }
                if (removed) broadcastDevices()
            }
        } catch (error: Exception) {
            if (running.get()) broadcastStatus(true, "设备发现启动失败：${error.message}")
        } finally {
            socket?.close()
            discoverySocket = null
        }
    }

    private fun announce(socket: DatagramSocket) {
        val announcement = JSONObject()
            .put("type", "announce")
            .put("protocol", 1)
            .put("deviceId", deviceId)
            .put("name", Build.MODEL.ifBlank { "Android" })
            .put("platform", "android")
            .put("tcpPort", ANDROID_TCP_PORT)
            .toString()
            .toByteArray(Charsets.UTF_8)

        val targets = LinkedHashSet<InetAddress>()
        targets.add(InetAddress.getByName("255.255.255.255"))
        try {
            val interfaces = NetworkInterface.getNetworkInterfaces()
            while (interfaces.hasMoreElements()) {
                val networkInterface = interfaces.nextElement()
                if (!networkInterface.isUp || networkInterface.isLoopback) continue
                networkInterface.interfaceAddresses.forEach { address ->
                    val ip = address.address
                    val broadcast = address.broadcast
                    if (ip is Inet4Address && broadcast != null) targets.add(broadcast)
                }
            }
        } catch (error: Exception) {
            broadcastStatus(true, "读取网络接口失败：${error.message}")
        }

        targets.forEach { address ->
            try {
                socket.send(DatagramPacket(announcement, announcement.size, address, DISCOVERY_PORT))
            } catch (error: Exception) {
                broadcastStatus(true, "设备广播失败：${error.message}")
            }
        }
    }

    private fun sendFile(uri: Uri, address: String, port: Int) {
        var name = "file"
        var size = -1L
        try {
            contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
                ?.use { cursor ->
                    if (cursor.moveToFirst()) {
                        val nameColumn = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                        val sizeColumn = cursor.getColumnIndex(OpenableColumns.SIZE)
                        if (nameColumn >= 0) name = cursor.getString(nameColumn) ?: name
                        if (sizeColumn >= 0 && !cursor.isNull(sizeColumn)) size = cursor.getLong(sizeColumn)
                    }
                }
            if (!safeFileName(name)) throw IOException("文件名不受支持")
            if (size < 0 || size > MAX_FILE_SIZE) throw IOException("无法读取文件大小或文件超过 2 GiB")
            val inputStream = contentResolver.openInputStream(uri) ?: throw IOException("无法打开所选文件")
            inputStream.use { fileInput ->
              Socket().use { socket ->
                  outboundSocket = socket
                  socket.connect(InetSocketAddress(address, port), 30_000)
                socket.soTimeout = 60_000
                val input = BufferedInputStream(socket.getInputStream())
                val output = BufferedOutputStream(socket.getOutputStream())
                writeJson(output, JSONObject().put("type", "offer").put("name", name).put("size", size))
                val reply = JSONObject(String(readProtocolLine(input), Charsets.UTF_8))
                when (reply.optString("type")) {
                    "reject" -> throw IOException("电脑拒绝接收：${reply.optString("reason")}")
                    "accept" -> Unit
                    else -> throw IOException("电脑响应格式错误")
                }

                val buffer = ByteArray(64 * 1024)
                var sent = 0L
                while (sent < size) {
                    val count = fileInput.read(buffer, 0, minOf(buffer.size.toLong(), size - sent).toInt())
                    if (count < 0) throw IOException("所选文件提前结束")
                    output.write(buffer, 0, count)
                    sent += count
                    broadcastProgress(SEND_TRANSFER_ID, sent, size, name)
                }
                output.flush()
                val completion = JSONObject(String(readProtocolLine(input), Charsets.UTF_8))
                if (completion.optString("type") != "done") throw IOException("电脑未确认文件保存完成")
                outboundSocket = null
              }
            }
            broadcastStatus(running.get(), "发送完成：$name")
        } catch (error: Exception) {
            outboundSocket = null
            broadcastStatus(running.get(), "发送失败：${error.message ?: "未知错误"}")
        } finally {
            outboundSocket = null
        }
    }

    private fun reserveDestination(directory: File, originalName: String): File {
        val dot = originalName.lastIndexOf('.')
        val stem = if (dot > 0) originalName.substring(0, dot) else originalName
        val extension = if (dot > 0) originalName.substring(dot) else ""
        synchronized(this) {
            var suffix = 0
            while (true) {
                val candidate = if (suffix == 0) File(directory, originalName)
                    else File(directory, "$stem ($suffix)$extension")
                if (candidate.createNewFile()) return candidate
                suffix++
            }
        }
    }

    private fun writeJson(output: BufferedOutputStream, json: JSONObject) {
        output.write(json.toString().toByteArray(Charsets.UTF_8))
        output.write('\n'.code)
        output.flush()
    }

    private fun showIncomingNotification(pending: PendingTransfer) {
        val openIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP
            putExtra(EXTRA_TRANSFER_ID, pending.id)
            putExtra(EXTRA_ADDRESS, pending.address)
            putExtra(EXTRA_NAME, pending.name)
            putExtra(EXTRA_SIZE, pending.size)
        }
        val content = PendingIntent.getActivity(
            this, notificationId(pending.id), openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
        val accept = decisionPendingIntent(pending.id, true)
        val reject = decisionPendingIntent(pending.id, false)
        val notification = Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle("收到文件：${pending.name}")
            .setContentText("${pending.address} · ${formatBytes(pending.size)} · 请确认接收")
            .setContentIntent(content)
            .setAutoCancel(false)
            .addAction(Notification.Action.Builder(null, "接收", accept).build())
            .addAction(Notification.Action.Builder(null, "拒绝", reject).build())
            .build()
        notificationManager.notify(notificationId(pending.id), notification)
    }

    private fun decisionPendingIntent(id: Long, accept: Boolean): PendingIntent {
        val intent = Intent(this, TransferService::class.java)
            .setAction(ACTION_DECIDE)
            .putExtra(EXTRA_TRANSFER_ID, id)
            .putExtra(EXTRA_ACCEPT, accept)
        val requestCode = (id * 2 + if (accept) 1 else 0).toInt()
        return PendingIntent.getService(
            this, requestCode, intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )
    }

    private fun serviceNotification(text: String = "正在发现设备并等待文件") =
        Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle("Wi-Fi 文件互传")
            .setContentText(text)
            .setOngoing(true)
            .setContentIntent(
                PendingIntent.getActivity(
                    this, 0, Intent(this, MainActivity::class.java),
                    PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
                )
            )
            .addAction(
                Notification.Action.Builder(
                    null, "停止接收",
                    PendingIntent.getService(
                        this, 1, Intent(this, TransferService::class.java).setAction(ACTION_STOP),
                        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
                    )
                ).build()
            )
            .build()

    private fun updateServiceNotification(text: String) {
        if (running.get()) notificationManager.notify(NOTIFICATION_SERVICE, serviceNotification(text))
    }

    private fun createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            notificationManager.createNotificationChannel(
                NotificationChannel(CHANNEL_ID, "文件传输", NotificationManager.IMPORTANCE_DEFAULT)
            )
        }
    }

    private fun broadcastStatus(active: Boolean, message: String) {
        sendBroadcast(Intent(ACTION_STATUS).setPackage(packageName)
            .putExtra(EXTRA_ACTIVE, active)
            .putExtra(EXTRA_MESSAGE, message))
    }

    private fun broadcastDevices() {
        val array = JSONArray()
        peers.values.sortedBy { it.device.name.lowercase() }.forEach { array.put(it.device.toJson()) }
        sendBroadcast(Intent(ACTION_DEVICES).setPackage(packageName).putExtra(EXTRA_DEVICES, array.toString()))
    }

    private fun broadcastOffer(pending: PendingTransfer) {
        sendBroadcast(
            Intent(ACTION_OFFER).setPackage(packageName)
                .putExtra(EXTRA_TRANSFER_ID, pending.id)
                .putExtra(EXTRA_ADDRESS, pending.address)
                .putExtra(EXTRA_NAME, pending.name)
                .putExtra(EXTRA_SIZE, pending.size)
        )
    }

    private fun broadcastProgress(id: Long, current: Long, total: Long, name: String) {
        sendBroadcast(
            Intent(ACTION_PROGRESS).setPackage(packageName)
                .putExtra(EXTRA_TRANSFER_ID, id)
                .putExtra(EXTRA_CURRENT, current)
                .putExtra(EXTRA_SIZE, total)
                .putExtra(EXTRA_NAME, name)
        )
    }

    private fun notificationId(id: Long) = (1000L + id % 1_000_000L).toInt()

    private data class SeenPeer(val device: PeerDevice, val lastSeen: Long)

    private class PendingTransfer(
        val id: Long,
        val socket: Socket,
        val name: String,
        val size: Long,
        val address: String
    ) {
        val decision = CountDownLatch(1)
        @Volatile var accepted: Boolean? = null
    }

    companion object {
        const val ACTION_STATUS = "com.example.lanfiletransfer.STATUS"
        const val ACTION_DEVICES = "com.example.lanfiletransfer.DEVICES"
        const val ACTION_OFFER = "com.example.lanfiletransfer.OFFER"
        const val ACTION_PROGRESS = "com.example.lanfiletransfer.PROGRESS"
        const val ACTION_DECIDE = "com.example.lanfiletransfer.DECIDE"
        const val ACTION_SEND = "com.example.lanfiletransfer.SEND"
        const val ACTION_CANCEL_SEND = "com.example.lanfiletransfer.CANCEL_SEND"
        const val ACTION_STOP = "com.example.lanfiletransfer.STOP"
        const val EXTRA_ACTIVE = "active"
        const val EXTRA_MESSAGE = "message"
        const val EXTRA_DEVICES = "devices"
        const val EXTRA_TRANSFER_ID = "transferId"
        const val EXTRA_ADDRESS = "address"
        const val EXTRA_NAME = "name"
        const val EXTRA_SIZE = "size"
        const val EXTRA_ACCEPT = "accept"
        const val EXTRA_CURRENT = "current"
        const val EXTRA_URI = "uri"
        const val EXTRA_PORT = "port"

        private const val CHANNEL_ID = "lan_file_transfer"
        private const val NOTIFICATION_SERVICE = 100
        private const val ANNOUNCEMENT_INTERVAL_MS = 3000L
        private const val DEVICE_EXPIRY_MS = 12_000L
        private const val PREFERENCES = "lan_file_transfer"
        private const val KEY_DEVICE_ID = "device_id"
        private const val SEND_TRANSFER_ID = 0L
    }
}
