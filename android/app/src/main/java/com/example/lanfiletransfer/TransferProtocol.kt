package com.example.lanfiletransfer

import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.IOException
import org.json.JSONObject

internal const val DISCOVERY_PORT = 8887
internal const val WINDOWS_TCP_PORT = 8888
internal const val ANDROID_TCP_PORT = 8889
internal const val MAX_FILE_SIZE = 2L * 1024L * 1024L * 1024L

internal data class PeerDevice(
    val id: String,
    val name: String,
    val address: String,
    val port: Int,
    val platform: String
) {
    fun toJson(): JSONObject = JSONObject()
        .put("deviceId", id)
        .put("name", name)
        .put("address", address)
        .put("tcpPort", port)
        .put("platform", platform)
}

internal fun readProtocolLine(input: BufferedInputStream, limit: Int = 4096): ByteArray {
    val output = ByteArrayOutputStream()
    while (true) {
        val value = input.read()
        if (value < 0) throw IOException("连接在收到完整响应前断开")
        if (value == '\n'.code) return output.toByteArray()
        if (output.size() >= limit) throw IOException("协议行超过 $limit 字节")
        if (value != '\r'.code) output.write(value)
    }
}

internal fun safeFileName(name: String): Boolean {
    if (name.isBlank() || name == "." || name == ".." || name.length > 255) return false
    if (name.endsWith('.') || name.endsWith(' ')) return false
    return name.none { it.code < 32 || it in charArrayOf('/', '\\', '<', '>', ':', '"', '|', '?', '*') }
}

internal fun formatBytes(bytes: Long): String {
    val units = arrayOf("B", "KB", "MB", "GB")
    var value = bytes.toDouble()
    var unit = 0
    while (value >= 1024.0 && unit < units.lastIndex) {
        value /= 1024.0
        unit++
    }
    return if (unit == 0) "$bytes ${units[unit]}" else String.format("%.1f %s", value, units[unit])
}
